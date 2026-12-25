// SPDX-License-Identifier: AGPL-3.0-only
//! Signal linked-device worker. Speaks protocol.hpp over fd 4 (SOCK_SEQPACKET).
use std::{cell::RefCell, collections::HashMap, rc::Rc, time::{SystemTime, UNIX_EPOCH}};

use futures::{channel::oneshot, pin_mut, StreamExt};
use presage::libsignal_service::{
    configuration::SignalServers,
    content::{Content, ContentBody, DataMessage, GroupContextV2},
};
use presage::model::{identity::OnNewIdentity, messages::Received};
use presage::proto::sync_message::Content as Sync;
use presage::store::{ContentExt, ContentsStore, MessageIterationOrder, MessagesQueryParams, Thread};
use presage::{manager::Registered, Manager};
use presage_store_sqlite::SqliteStore;
use sha2::{Digest, Sha256};

const SIZE: usize = 2080;
const MAGIC: u32 = 0x4154474d;
// Kind, as numbered in protocol.hpp
const CONFIGURE: u32 = 1;
const LOAD_CHATS: u32 = 8;
const OPEN_CHAT: u32 = 9;
const SEND_TEXT: u32 = 10;
const CLOSE: u32 = 11;
const STATE: u32 = 64;
const ERROR: u32 = 66;
const CHAT: u32 = 67;
const CHATS_DONE: u32 = 68;
const MESSAGE: u32 = 69;
const MESSAGES_DONE: u32 = 70;
// AuthState
const CONFIRM_ELSEWHERE: u32 = 8;
const READY: u32 = 9;
const NEED_VAULT: u32 = 11;

type Client = Manager<SqliteStore, Registered>;
type Chats = Rc<RefCell<HashMap<i64, Thread>>>;

fn emit(kind: u32, value: u32, primary: i64, secondary: i64, text: &str) {
    let mut p = [0u8; SIZE];
    for (at, v) in [(0, MAGIC), (4, 1), (8, kind), (12, value)] {
        p[at..at + 4].copy_from_slice(&v.to_ne_bytes());
    }
    p[16..24].copy_from_slice(&primary.to_ne_bytes());
    p[24..32].copy_from_slice(&secondary.to_ne_bytes());
    let mut n = text.len().min(SIZE - 33);
    while !text.is_char_boundary(n) {
        n -= 1;
    }
    p[32..32 + n].copy_from_slice(&text.as_bytes()[..n]);
    unsafe { libc::send(4, p.as_ptr().cast(), SIZE, libc::MSG_NOSIGNAL) };
}

struct Packet {
    kind: u32,
    primary: i64,
    text: String,
}

fn read_packet() -> Option<Packet> {
    let mut p = [0u8; SIZE];
    if unsafe { libc::recv(4, p.as_mut_ptr().cast(), SIZE, 0) } != SIZE as isize {
        return None;
    }
    let word = |at: usize| u32::from_ne_bytes(p[at..at + 4].try_into().unwrap());
    let end = p[32..].iter().position(|&b| b == 0)?;
    if word(0) != MAGIC || word(4) != 1 {
        return None;
    }
    Some(Packet {
        kind: word(8),
        primary: i64::from_ne_bytes(p[16..24].try_into().unwrap()),
        text: String::from_utf8_lossy(&p[32..32 + end]).into_owned(),
    })
}

/// The UI wants a numeric chat id; derive a stable one from the thread.
fn chat_id(chats: &Chats, thread: &Thread) -> i64 {
    let hash = Sha256::digest(thread.to_string().as_bytes());
    let id = i64::from_le_bytes(hash[..8].try_into().unwrap()) & i64::MAX;
    chats.borrow_mut().insert(id, thread.clone());
    id
}

/// (outgoing, body) for messages that have text.
fn text_of(content: &Content) -> Option<(bool, &str)> {
    match &content.body {
        ContentBody::DataMessage(d) => Some((false, d.body.as_deref()?)),
        ContentBody::SynchronizeMessage(s) => match &s.content {
            Some(Sync::Sent(sent)) => Some((true, sent.message.as_ref()?.body.as_deref()?)),
            _ => None,
        },
        _ => None,
    }
}

async fn history(client: &Client, thread: &Thread, limit: u64) -> Vec<Content> {
    let query = MessagesQueryParams {
        range: ..,
        limit: Some(limit),
        order: MessageIterationOrder::TimestampDescending,
    };
    match client.store().messages(thread, query).await {
        Ok(found) => found.filter_map(Result::ok).collect(),
        Err(e) => {
            emit(ERROR, 0, 0, 0, &format!("Could not read messages: {e}"));
            Vec::new()
        }
    }
}

async fn emit_message(client: &Client, id: i64, content: &Content) {
    let Some((outgoing, body)) = text_of(content) else { return };
    let sender = if outgoing {
        "You".to_string()
    } else {
        match client.store().contact_by_id(&content.metadata.sender).await {
            Ok(Some(c)) if !c.name.is_empty() => c.name,
            _ => "Signal user".to_string(),
        }
    };
    // flags: bit 0 outgoing, bits 1-2 status, bit 3 text
    let flags = 8 | if outgoing { 1 | (1 << 1) } else { 0 };
    emit(MESSAGE, flags, id, content.timestamp() as i64, &format!("{sender}\n\n{body}"));
}

async fn load_chats(client: &Client, chats: &Chats) {
    let mut threads = Vec::new();
    if let Ok(all) = client.store().contacts().await {
        for c in all.filter_map(Result::ok) {
            let service = presage::libsignal_service::protocol::Aci::from(c.uuid).into();
            threads.push((Thread::Contact(service), c.name));
        }
    }
    if let Ok(all) = client.store().groups().await {
        for (key, group) in all.filter_map(Result::ok) {
            threads.push((Thread::Group(key), group.title));
        }
    }
    let mut rows = Vec::new();
    for (thread, name) in threads {
        let recent = history(client, &thread, 20).await;
        let Some((at, preview)) = recent.iter().find_map(|c| Some((c.timestamp(), text_of(c)?.1))) else {
            continue;
        };
        let name = if name.is_empty() { "Signal chat".to_string() } else { name };
        let preview = preview.replace('\n', " ");
        rows.push((at, chat_id(chats, &thread), format!("{name}\n{preview}\n")));
    }
    rows.sort_by(|a, b| b.0.cmp(&a.0));
    for (_, id, row) in rows.into_iter().take(50) {
        emit(CHAT, 0, id, 0, &row);
    }
    emit(CHATS_DONE, 0, 0, 0, "");
}

async fn send_text(client: &mut Client, thread: &Thread, body: String) -> Result<Content, String> {
    let now = SystemTime::now().duration_since(UNIX_EPOCH).map_err(|e| e.to_string())?.as_millis() as u64;
    let mut message = DataMessage { body: Some(body), timestamp: Some(now), ..Default::default() };
    match thread {
        Thread::Contact(who) => client.send_message(*who, message, now).await,
        Thread::Group(key) => {
            let group = client.store().group(*key).await.map_err(|e| e.to_string())?;
            let revision = group.ok_or("unknown group")?.revision;
            message.group_v2 = Some(GroupContextV2 {
                master_key: Some(key.to_vec()),
                revision: Some(revision),
                ..Default::default()
            });
            client.send_message_to_group(key, message, now).await
        }
    }
    .map_err(|e| e.to_string())
}

/// Opens the encrypted store; links as a new device only if it was never linked.
async fn open(password: &str) -> Result<Client, String> {
    if password.is_empty() {
        return Err("A vault password is required".into());
    }
    let dir = std::env::var("SIGNAL_STATE").unwrap_or_else(|_| "/state".into());
    let store = SqliteStore::open_with_passphrase(&format!("{dir}/signal.db"), Some(password), OnNewIdentity::Trust)
        .await
        .map_err(|e| format!("Could not open the vault: {e}"))?;
    match Manager::load_registered(store.clone()).await {
        Ok(client) => Ok(client),
        Err(presage::Error::NotYetRegisteredError) => {
            let (tx, rx) = oneshot::channel();
            let link = Manager::link_secondary_device(store, SignalServers::Production, "OrangeFox".into(), tx);
            let show = async {
                if let Ok(url) = rx.await {
                    emit(STATE, CONFIRM_ELSEWHERE, 0, 0, url.as_str());
                }
            };
            futures::future::join(link, show).await.0.map_err(|e| format!("Linking failed: {e}"))
        }
        Err(e) => Err(format!("Could not load the session: {e}")),
    }
}

async fn receive(mut client: Client, chats: Chats) {
    let reader = client.clone();
    match client.receive_messages().await {
        Ok(stream) => {
            pin_mut!(stream);
            while let Some(item) = stream.next().await {
                if let Received::Content(content) = item {
                    if let Ok(thread) = Thread::try_from(&*content) {
                        emit_message(&reader, chat_id(&chats, &thread), &content).await;
                    }
                }
            }
            emit(ERROR, 0, 0, 0, "Disconnected from Signal");
        }
        Err(e) => emit(ERROR, 0, 0, 0, &format!("Could not receive: {e}")),
    }
}

async fn run(mut input: tokio::sync::mpsc::UnboundedReceiver<Packet>) {
    let chats = Chats::default();
    let mut client: Option<Client> = None;
    emit(STATE, NEED_VAULT, 0, 0, "Unlock the Signal session");
    while let Some(packet) = input.recv().await {
        match (packet.kind, client.as_mut()) {
            (CLOSE, _) => break,
            (CONFIGURE, None) => match open(&packet.text).await {
                Ok(ready) => {
                    tokio::task::spawn_local(receive(ready.clone(), chats.clone()));
                    client = Some(ready);
                    emit(STATE, READY, 0, 0, "");
                }
                Err(e) => {
                    emit(ERROR, 0, 0, 0, &e);
                    emit(STATE, NEED_VAULT, 0, 0, "Try again");
                }
            },
            (LOAD_CHATS, Some(c)) => load_chats(c, &chats).await,
            (OPEN_CHAT, Some(c)) => {
                let thread = chats.borrow().get(&packet.primary).cloned();
                if let Some(thread) = thread {
                    for content in history(c, &thread, 100).await.iter().rev() {
                        emit_message(c, packet.primary, content).await;
                    }
                    emit(MESSAGES_DONE, 0, packet.primary, 0, "");
                }
            }
            (SEND_TEXT, Some(c)) => {
                let thread = chats.borrow().get(&packet.primary).cloned();
                match thread {
                    Some(thread) => match send_text(c, &thread, packet.text).await {
                        Ok(sent) => emit_message(c, packet.primary, &sent).await,
                        Err(e) => emit(ERROR, 0, 0, 0, &format!("Message could not be sent: {e}")),
                    },
                    None => emit(ERROR, 0, 0, 0, "Unknown chat"),
                }
            }
            _ => emit(ERROR, 0, 0, 0, "Not supported by the Signal worker yet"),
        }
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args != ["--isolated-ipc-v1"] || unsafe { libc::fcntl(4, libc::F_GETFD) } < 0 {
        std::process::exit(78);
    }
    let (tx, rx) = tokio::sync::mpsc::unbounded_channel();
    std::thread::spawn(move || {
        while let Some(packet) = read_packet() {
            if tx.send(packet).is_err() {
                break;
            }
        }
    });
    let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build().expect("runtime");
    tokio::task::LocalSet::new().block_on(&runtime, run(rx));
}
