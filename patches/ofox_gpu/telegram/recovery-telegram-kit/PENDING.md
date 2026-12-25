# Pending

## Test first
- [ ] Turnip on KGSL can render into a buffer shared by OrangeFox (dma-buf). Stop here if not.

## Display
- [ ] Port scanout buffer export/present from AERA's `graphics_drm.cpp`
- [ ] GPU renderer (freedreno), text atlas, touch scrolling, keyboard
- [ ] Hand the screen and input back to OrangeFox on exit or crash

## UI
- [ ] Vault, login and two-step screens
- [ ] Chat list, conversation, photo viewer, file picker, downloads

## Backend changes
- [ ] Message and chat timestamps
- [ ] Media gallery (`searchChatMessages` with a filter, paged)
- [ ] Video and document thumbnails
- [ ] Online status, chat folders (tabs in the design)

## Integration
- [ ] Jail launcher with `/dev/kgsl-3d0`, private state folder, hash check of the payload
- [ ] Map runtime paths (`/state`, `/sdcard`) to recovery paths
- [ ] Run the runtime workflow and fix what fails

## Later
Video is silent. Audio is out of scope.
- [ ] Download, then play with GStreamer (H.264, VP8, VP9)
- [ ] Upload frames to the GPU for color conversion and scaling
- [ ] Show only Download for videos that cannot be decoded
