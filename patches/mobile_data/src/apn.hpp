/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
// Picks data APNs for a SIM's home network from an Android apns-conf.xml.
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace aera::mobile {
struct Apn { std::string name,user,password; unsigned auth=0; int rank=0; };

inline std::string XmlText(const std::string &in) {
  static const std::pair<const char *,char> entities[]={
      {"&amp;",'&'},{"&lt;",'<'},{"&gt;",'>'},{"&quot;",'"'},{"&apos;",'\''}};
  std::string out;
  for(size_t i=0;i<in.size();) {
    bool found=false;
    for(const auto &e:entities) {
      const std::string key=e.first;
      if(in.compare(i,key.size(),key)==0){out+=e.second;i+=key.size();found=true;break;}
    }
    if(!found)out+=in[i++];
  }
  return out;
}

// Attributes of one element; pos starts after "<apn" and ends after '>'.
inline std::map<std::string,std::string> XmlAttributes(const std::string &xml,size_t &pos) {
  std::map<std::string,std::string> out;
  const char *space=" \t\r\n";
  while(pos<xml.size()) {
    pos=xml.find_first_not_of(space,pos);
    if(pos==std::string::npos||xml[pos]=='>'||xml[pos]=='/')break;
    const size_t equals=xml.find('=',pos);
    if(equals==std::string::npos)break;
    std::string key=xml.substr(pos,equals-pos);
    key.erase(key.find_last_not_of(space)+1);
    const size_t open=xml.find_first_not_of(space,equals+1);
    if(open==std::string::npos||(xml[open]!='"'&&xml[open]!='\''))break;
    const size_t close=xml.find(xml[open],open+1);
    if(close==std::string::npos)break;
    out[key]=XmlText(xml.substr(open+1,close-open-1));
    pos=close+1;
  }
  pos=pos<xml.size()?xml.find('>',pos):std::string::npos;
  pos=pos==std::string::npos?xml.size():pos+1;
  return out;
}

// Usable IPv4 data APNs for mcc/mnc (strings, as in the file), best first.
inline std::vector<Apn> FindApns(const std::string &xml,const std::string &mcc,const std::string &mnc) {
  std::vector<Apn> out;
  size_t pos=0;
  while((pos=xml.find('<',pos))!=std::string::npos) {
    if(xml.compare(pos,4,"<!--")==0) {
      pos=xml.find("-->",pos+4);
      if(pos==std::string::npos)break;
      continue;
    }
    if(xml.compare(pos,4,"<apn")!=0||pos+4>=xml.size()||
        std::string(" \t\r\n").find(xml[pos+4])==std::string::npos){++pos;continue;}
    pos+=4;
    auto a=XmlAttributes(xml,pos);
    if(a["mcc"]!=mcc||a["mnc"]!=mnc)continue;
    // MVNO entries need SPN/GID matching, which is not available here.
    if(!a["mvno_type"].empty()||a["carrier_enabled"]=="false")continue;
    if(a["protocol"]=="IPV6")continue; // the session is IPv4 only
    const std::string types=","+a["type"]+",";
    if(!a["type"].empty()&&types.find(",default,")==std::string::npos&&
        types.find(",*,")==std::string::npos)continue;
    Apn apn;apn.name=a["apn"];
    if(apn.name.empty()||apn.name.size()>100||apn.name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_")!=std::string::npos)continue;
    apn.user=a["user"];apn.password=a["password"];
    const std::string auth=a["authtype"];
    if(auth.size()==1&&auth[0]>='0'&&auth[0]<='3')apn.auth=auth[0]-'0';
    else apn.auth=apn.user.empty()?0:3;
    // Plain internet entries before WAP proxy and combined MMS ones.
    apn.rank=(a["proxy"].empty()?0:2)+(a["mmsc"].empty()?0:1);
    const bool duplicate=std::any_of(out.begin(),out.end(),[&](const Apn &o){
      return o.name==apn.name&&o.user==apn.user&&o.password==apn.password&&o.auth==apn.auth;});
    if(!duplicate)out.push_back(apn);
  }
  std::stable_sort(out.begin(),out.end(),[](const Apn &x,const Apn &y){return x.rank<y.rank;});
  return out;
}

// QMI reports the MNC as a number, so try both two and three digit spellings.
inline std::vector<Apn> FindApns(const std::string &xml,unsigned mcc,unsigned mnc) {
  char country[8],network[8];
  snprintf(country,sizeof(country),"%03u",mcc);
  snprintf(network,sizeof(network),"%02u",mnc);
  auto out=FindApns(xml,std::string(country),std::string(network));
  if(out.empty()&&mnc<100) {
    snprintf(network,sizeof(network),"%03u",mnc);
    out=FindApns(xml,std::string(country),std::string(network));
  }
  return out;
}
}
