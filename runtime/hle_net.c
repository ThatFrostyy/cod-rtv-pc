// Two-player ad hoc transport. Default to loopback. An explicit peer IPv4
// address selects a LAN partner. The guest never supplies a host address.
#include "rtv_hle.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET Sock;
#define BAD INVALID_SOCKET
#define close_fd closesocket
#define sockerr WSAGetLastError()
#define PENDING WSAEWOULDBLOCK
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <unistd.h>
typedef int Sock;
#define BAD (-1)
#define close_fd close
#define sockerr errno
#define PENDING EINPROGRESS
#endif
#define H(n) static void h_##n(CPU *c)
#define R(n) {#n,h_##n}
#define AGAIN 0x80410709u
#define INVALID 0x80410701u
#define LOST 0x8041070cu
#define COUNT 16
typedef struct { Sock fd; int used, state; u16 port, remote; } Endpoint;
static Endpoint ep[COUNT];
static Sock control = BAD;
static u32 peer_ip, local_ip;
static u8 mac[6] = {2,0x52,0x54,0x56,0,1}, peer[6];
static u32 handler, arg, event, state, matching, mode, scratch;
static int active, joined, busy, seen, established;
static char group[8], remote_group[8];
static u8 hello[2048];
static u32 hello_len;
static u64 last, next_poll, next_send;
static u16 port_for(int id,u16 port) { return htons(20000 + (id-1)*20000 + port%20000); }
static struct sockaddr_in addr(u32 ip,u16 port) {
  struct sockaddr_in a = {0};
  a.sin_family=AF_INET; a.sin_addr.s_addr=ip; a.sin_port=port;
  return a;
}
static void nonblock(Sock fd) {
#ifdef _WIN32
  u_long flag=1; ioctlsocket(fd,FIONBIO,&flag);
#else
  int flag=1; ioctl(fd,FIONBIO,&flag);
#endif
}
static Sock bind_port(int type,u16 port) {
  Sock fd=socket(AF_INET,type,0);
  if (fd==BAD) return BAD;
  nonblock(fd);
  struct sockaddr_in a=addr(local_ip,port);
  if (bind(fd,(struct sockaddr*)&a,sizeof a)) { close_fd(fd); return BAD; }
  return fd;
}
#ifdef _WIN32
extern HWND rtv_game_window(void);
static INT_PTR CALLBACK setup(HWND dlg, UINT msg, WPARAM w, LPARAM l) {
  static char address[16];
  if (msg==WM_INITDIALOG) {
    CheckRadioButton(dlg,201,202,200+mac[5]);
    SendDlgItemMessageA(dlg,203,EM_SETLIMITTEXT,15,0);
    SetDlgItemTextA(dlg,203,address);
    SetFocus(GetDlgItem(dlg,203));
    return FALSE;
  }
  if (msg!=WM_COMMAND) return FALSE;
  if (LOWORD(w)==IDCANCEL) { EndDialog(dlg,0); return TRUE; }
  if (LOWORD(w)!=IDOK) return FALSE;
  GetDlgItemTextA(dlg,203,address,sizeof address);
  if (inet_pton(AF_INET,address,&peer_ip)!=1 || !peer_ip || ntohl(peer_ip)>=0xe0000000u) {
    MessageBoxA(dlg,"Enter the other player's IPv4 address, e.g. 192.168.1.42.",
                "Invalid address",MB_ICONWARNING);
    SetFocus(GetDlgItem(dlg,203));
    return TRUE;
  }
  EndDialog(dlg,IsDlgButtonChecked(dlg,202)==BST_CHECKED ? 2 : 1);
  return TRUE;
}
#endif
static int init(void) {
  if (control!=BAD) return 1;
#ifdef _WIN32
  static int ready;
  if (!ready) { WSADATA data; if (WSAStartup(MAKEWORD(2,2),&data)) return 0; ready=1; }
#endif
  const char *ip=getenv("RTV_PEER");
#ifdef _WIN32
  if (!ip && !getenv("RTV_PLAYER")) {
    INT_PTR role=DialogBoxA(GetModuleHandleA(NULL),MAKEINTRESOURCEA(102),rtv_game_window(),setup);
    if (role<1) return 0;
    mac[5]=role;
    _putenv_s("RTV_NAME",role==2 ? "Guest" : "Host");
  } else
#endif
  {
    if (!ip) ip="127.0.0.1";
    if (inet_pton(AF_INET,ip,&peer_ip)!=1) return 0;
    mac[5]=getenv("RTV_PLAYER") && !strcmp(getenv("RTV_PLAYER"),"2") ? 2 : 1;
  }
  local_ip=peer_ip==htonl(INADDR_LOOPBACK) ? peer_ip : htonl(INADDR_ANY);
  memcpy(peer,mac,6); peer[5]=3-mac[5];
  control=bind_port(SOCK_DGRAM,htons(19000+mac[5]));
  if (control==BAD) return 0;
  if (!scratch) scratch=guest_alloc(2080,16,0,"adhoc");
  return scratch!=0;
}
static void announce(int kind,const void *data,u32 len) {
  if (control==BAD || len>sizeof hello) return;
  u8 msg[2064]={'R','T','V',1,kind,mac[5],mode,active};
  memcpy(msg+8,group,8);
  if (len) memcpy(msg+16,data,len);
  struct sockaddr_in a=addr(peer_ip,htons(19000+peer[5]));
  sendto(control,(const char*)msg,16+len,0,(struct sockaddr*)&a,sizeof a);
}
static void notify(CPU *c,u32 kind,const u8 *data,u32 n) {
  if (!matching || !active || !scratch) return;
  memcpy(gptr(scratch),peer,6);
  if (n) memcpy(gptr(scratch+16),data,n);
  CPU save=*c;
  c->r[29]-=256; c->r[8]=n ? scratch+16 : 0;
  guest_call(c,matching,1,kind,scratch,n);
  *c=save;
}
void net_poll(CPU *c) {
  if (control==BAD || busy) return;
  u64 now=now_us();
  if (!event && now<next_poll) return;
  next_poll=now+10000;
  busy=1;
  if (event && handler) {
    CPU save=*c; u32 e=event; event=0;
    c->r[29]-=256; guest_call(c,handler,e,0,arg,0); *c=save;
  }
  if (state && now>=next_send) {
    announce(active && mode!=2 ? 1 : 0,hello,hello_len);
    next_send=now+300000;
  }
  for (int i=0;i<8 && control!=BAD;i++) {
    struct sockaddr_in from;
    socklen_t size=sizeof from;
    u8 msg[2064];
    int n=recvfrom(control,(char*)msg,sizeof msg,0,(struct sockaddr*)&from,&size);
    if (n<0) break;
    if (n<16 || from.sin_addr.s_addr!=peer_ip || from.sin_port!=htons(19000+peer[5]) ||
        memcmp(msg,"RTV\1",4) || msg[5]!=peer[5]) continue;
    last=now; seen=1; memcpy(remote_group,msg+8,8);
    if (!active || memcmp(group,remote_group,8)) continue;
    int kind=msg[4];
    if (kind==1 && !joined && mode!=1) notify(c,1,msg+16,n-16);
    if (kind==2 && mode!=2) { joined=1; notify(c,2,msg+16,n-16); }
    if (kind==6 && !established) {
      established=1; announce(7,NULL,0);
      notify(c,6,msg+16,n-16); notify(c,7,NULL,0);
    }
    if (kind==7 && !established) { established=1; notify(c,7,NULL,0); }
    if (kind==5 || kind==10) { joined=established=0; notify(c,kind,NULL,0); }
  }
  if (seen && now-last>5000000) {
    seen=joined=0;
    if (established) { established=0; notify(c,8,NULL,0); }
  }
  busy=0;
}
H(sceNetInit) { RET(init()?0:-1); }
H(sceNetTerm) {
  for (int i=1;i<COUNT;i++) if (ep[i].used) { close_fd(ep[i].fd); ep[i].used=0; }
  if (control!=BAD) close_fd(control);
  control=BAD; seen=active=state=handler=event=matching=joined=established=0; RET(0);
}
H(sceWlanGetSwitchState) { RET(1); }
H(sceNetGetLocalEtherAddr) { memcpy(gptr(A0),mac,6); RET(0); }
H(sceNetEtherNtostr) {
  u8 *m=gptr(A0);
  snprintf(gptr(A1),18,"%02x:%02x:%02x:%02x:%02x:%02x",m[0],m[1],m[2],m[3],m[4],m[5]); RET(0);
}
H(sceNetGetMallocStat) { ST32(A0,131072); ST32(A0+4,0); ST32(A0+8,131072); RET(0); }
H(sceNetAdhocctlAddHandler) { handler=A0; arg=A1; RET(1); }
H(sceNetAdhocctlDelHandler) { handler=0; event=0; RET(0); }
H(sceNetAdhocctlGetState) { ST32(A0,state); RET(0); }
H(sceNetAdhocctlConnect) {
  memset(group,0,8); if (A0) memcpy(group,gptr(A0),8);
  state=event=1; next_send=0; RET(0);
}
H(sceNetAdhocctlJoin) { A0+=8; h_sceNetAdhocctlConnect(c); }
H(sceNetAdhocctlDisconnect) { announce(10,NULL,0); state=0; event=2; joined=established=0; RET(0); }
H(sceNetAdhocctlScan) { event=3; RET(0); }
H(sceNetAdhocctlGetScanInfo) {
  u32 len=seen?28:0;
  if (A1 && len && LD32(A0)>=len) {
    memset(gptr(A1),0,len); ST32(A1+4,1);
    memcpy(gptr(A1+8),remote_group,8); memcpy(gptr(A1+16),peer,6);
  }
  ST32(A0,len); RET(0);
}
H(sceNetAdhocctlGetPeerList) {
  u32 len=seen && !memcmp(group,remote_group,8)?152:0;
  if (A1 && len && LD32(A0)>=len) {
    memset(gptr(A1),0,len); snprintf(gptr(A1+4),128,"Player %u",peer[5]);
    memcpy(gptr(A1+132),peer,6); ST32(A1+140,peer_ip);
    ST32(A1+144,last); ST32(A1+148,last>>32);
  }
  ST32(A0,len); RET(0);
}
H(sceNetAdhocMatchingCreate) {
  mode=A0; matching=LD32(c->r[29]); hello_len=0; joined=established=0; RET(1);
}
static void set_hello(u32 len,u32 p) {
  hello_len=p && len<=sizeof hello ? len : 0;
  if (hello_len) memcpy(hello,gptr(p),hello_len);
  next_send=0;
}
H(sceNetAdhocMatchingStart) { set_hello(A5,c->r[10]); active=1; RET(0); }
H(sceNetAdhocMatchingSetHelloOpt) { set_hello(A1,A2); RET(0); }
H(sceNetAdhocMatchingSelectTarget) {
  announce(mode==1 || joined ? 6 : 2,gptr(A3),A2); joined=1; RET(0);
}
H(sceNetAdhocMatchingCancelTarget) { announce(5,NULL,0); joined=established=0; RET(0); }
H(sceNetAdhocMatchingStop) { active=0; joined=established=0; RET(0); }
H(ok) { RET(0); }

static int add_endpoint(Sock fd,u16 port,u16 remote,int status) {
  if (fd==BAD) return -1;
  for (int i=1;i<COUNT;i++) if (!ep[i].used) {
    ep[i]=(Endpoint){fd,1,status,port,remote};
    return i;
  }
  close_fd(fd); return -1;
}
#define GET_EP() if (!A0 || A0>=COUNT || !ep[A0].used) { RET(INVALID); return; } Endpoint *e=&ep[A0]
H(sceNetAdhocPdpCreate) { RET(add_endpoint(bind_port(SOCK_DGRAM,port_for(mac[5],A1)),A1,0,0)); }
H(sceNetAdhocPdpDelete) { GET_EP(); close_fd(e->fd); e->used=0; RET(0); }
H(sceNetAdhocPdpSend) {
  GET_EP();
  struct sockaddr_in a=addr(peer_ip,port_for(peer[5],A2));
  if (A4>65507) { RET(INVALID); return; }
  int n=sendto(e->fd,gptr(A3),A4,0,(struct sockaddr*)&a,sizeof a);
  RET(n<0?AGAIN:0);
}
H(sceNetAdhocPdpRecv) {
  GET_EP();
  struct sockaddr_in a;
  socklen_t len=sizeof a;
  u32 cap=LD32(A4);
  if (cap>65535) cap=65535;
  int n=recvfrom(e->fd,gptr(A3),cap,0,(struct sockaddr*)&a,&len);
  int port=n>=0 ? ntohs(a.sin_port)-20000*peer[5] : -1;
  if (n<0 || a.sin_addr.s_addr!=peer_ip || port<0 || port>=20000) { RET(AGAIN); return; }
  memcpy(gptr(A1),peer,6); ST16(A2,port); ST32(A4,n); RET(0);
}
H(sceNetAdhocPtpListen) {
  Sock fd=bind_port(SOCK_STREAM,port_for(mac[5],A1));
  if (fd!=BAD && listen(fd,4)) { close_fd(fd); fd=BAD; }
  RET(add_endpoint(fd,A1,0,1));
}
H(sceNetAdhocPtpOpen) {
  Sock fd=bind_port(SOCK_STREAM,A1 ? port_for(mac[5],A1):0);
  RET(add_endpoint(fd,A1,A3,0));
}
H(sceNetAdhocPtpConnect) {
  GET_EP();
  if (e->state==4) { RET(0); return; }
  if (!e->state) {
    struct sockaddr_in a=addr(peer_ip,port_for(peer[5],e->remote));
    if (!connect(e->fd,(struct sockaddr*)&a,sizeof a)) { e->state=4; RET(0); return; }
    if (sockerr!=PENDING) { RET(LOST); return; }
    e->state=2;
  }
  fd_set w; FD_ZERO(&w); FD_SET(e->fd,&w);
  struct timeval t={0,0};
  if (select((int)e->fd+1,NULL,&w,NULL,&t)<=0) { RET(AGAIN); return; }
  int err; socklen_t len=sizeof err;
  if (getsockopt(e->fd,SOL_SOCKET,SO_ERROR,(char*)&err,&len) || err) { RET(LOST); return; }
  e->state=4; RET(0);
}
H(sceNetAdhocPtpAccept) {
  GET_EP();
  struct sockaddr_in a; socklen_t len=sizeof a;
  Sock fd=accept(e->fd,(struct sockaddr*)&a,&len);
  if (fd==BAD) { RET(AGAIN); return; }
  if (a.sin_addr.s_addr!=peer_ip) { close_fd(fd); RET(AGAIN); return; }
  nonblock(fd);
  u16 remote=ntohs(a.sin_port)-peer[5]*20000;
  if (A1) memcpy(gptr(A1),peer,6);
  if (A2) ST16(A2,remote);
  RET(add_endpoint(fd,e->port,remote,4));
}
static void transfer(CPU *c,int write_data) {
  GET_EP();
  u32 len=LD32(A2);
  if (len>0x100000) { RET(INVALID); return; }
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
  int n=write_data ? send(e->fd,gptr(A1),len,MSG_NOSIGNAL) : recv(e->fd,gptr(A1),len,0);
  if (n<0) {
#ifdef _WIN32
    RET(sockerr==WSAEWOULDBLOCK?AGAIN:LOST);
#else
    RET(errno==EAGAIN?AGAIN:LOST);
#endif
    return;
  }
  if (!n && len) { e->state=0; RET(LOST); return; }
  ST32(A2,n); RET(0);
}
H(sceNetAdhocPtpSend) { transfer(c,1); }
H(sceNetAdhocPtpRecv) { transfer(c,0); }
H(sceNetAdhocGetPtpStat) {
  u32 n=0,prev=0;
  for (int i=1;i<COUNT;i++) if (ep[i].used && (ep[i].remote || ep[i].state)) {
    u32 p=A1+n;
    n+=36;
    if (!A1 || n>LD32(A0)) continue;
    if (prev) ST32(prev,p);
    prev=p; memset(gptr(p),0,36); ST32(p+4,i);
    memcpy(gptr(p+8),mac,6); memcpy(gptr(p+14),peer,6);
    ST16(p+20,ep[i].port); ST16(p+22,ep[i].remote);
    unsigned long count=0;
#ifdef _WIN32
    ioctlsocket(ep[i].fd,FIONREAD,&count);
#else
    ioctl(ep[i].fd,FIONREAD,&count);
#endif
    ST32(p+28,count); ST32(p+32,ep[i].state);
  }
  ST32(A0,n); RET(0);
}
static const HleReg regs[] = {
  {"sceWlanGetEtherAddr", h_sceNetGetLocalEtherAddr},
  R(sceWlanGetSwitchState),
  {"sceNetAdhocMatchingInit", h_ok},
  R(sceNetAdhocMatchingStop),
  R(sceNetAdhocMatchingSelectTarget),
  {"sceNetAdhocMatchingTerm", h_ok},
  R(sceNetAdhocMatchingStart),
  R(sceNetAdhocMatchingSetHelloOpt),
  R(sceNetAdhocMatchingCreate),
  R(sceNetAdhocMatchingCancelTarget),
  {"sceNetAdhocMatchingDelete", h_sceNetAdhocMatchingStop},
  R(sceNetAdhocctlScan),
  R(sceNetAdhocctlConnect),
  R(sceNetAdhocctlAddHandler),
  R(sceNetAdhocctlDisconnect),
  R(sceNetAdhocctlJoin),
  R(sceNetAdhocctlDelHandler),
  R(sceNetAdhocctlGetState),
  R(sceNetAdhocctlGetScanInfo),
  {"sceNetAdhocctlTerm", h_ok},
  R(sceNetAdhocctlGetPeerList),
  {"sceNetAdhocctlInit", h_ok},
  {"sceNetAdhocctlCreate", h_sceNetAdhocctlConnect},
  {"sceNetAdhocPtpClose", h_sceNetAdhocPdpDelete},
  R(sceNetAdhocPtpSend),
  R(sceNetAdhocPdpCreate),
  R(sceNetAdhocPdpDelete),
  R(sceNetAdhocPtpOpen),
  R(sceNetAdhocPtpRecv),
  {"sceNetAdhocPtpFlush", h_ok},
  R(sceNetAdhocPtpAccept),
  {"sceNetAdhocTerm", h_ok},
  R(sceNetAdhocPdpSend),
  R(sceNetAdhocGetPtpStat),
  R(sceNetAdhocPdpRecv),
  R(sceNetAdhocPtpListen),
  {"sceNetAdhocInit", h_ok},
  R(sceNetAdhocPtpConnect),
  R(sceNetGetLocalEtherAddr),
  R(sceNetTerm),
  R(sceNetInit),
  R(sceNetEtherNtostr),
  R(sceNetGetMallocStat),
};
void hle_net_register(void) { hle_add(regs,sizeof regs/sizeof *regs); }
