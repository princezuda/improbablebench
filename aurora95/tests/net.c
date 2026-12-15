/* Standalone native protocol tests, no sockets or device I/O. */
#include <assert.h>
#include <stdio.h>
#include "../src/net.c"
volatile u32 ticks;
static const char *fixed="";
const char *reg_get(const char *key){
    if(ieq(key,"Net.IP"))return fixed;
    if(ieq(key,"Net.Mask"))return "255.255.255.0";
    return "10.0.0.1";
}
static char report[256];
void net_report(const char *s){copy(report,s,sizeof report);}
void trace(const char *s){(void)s;}
void dirty(void){}
void clip(int x,int y,int w,int h){(void)x;(void)y;(void)w;(void)h;}
void button(int x,int y,int w,int h,const char *s,int d){clip(x,y,w,h);(void)s;(void)d;}
void rect(int x,int y,int w,int h,u32 z){clip(x,y,w,h);(void)z;}
void text(int x,int y,const char *s,u32 z){rect(x,y,8,16,z);(void)s;}
void glyph(int x,int y,u8 ch,u32 z){rect(x,y,8,16,z);(void)ch;}
void bevel(int x,int y,int w,int h,int s){rect(x,y,w,h,s);}

static Octet packet[FRAME],their_mac[6]={2,1,2,3,4,5};
enum {SERVER=0x0a000001,CLIENT=0x0a000010,REMOTE=0x60123456};
static void ipv4_in(int proto,Addr src,Addr dst,int n){
    memcpy(packet,mac,6);
    memcpy(packet+6,their_mac,6);
    put16(packet+12,0x800);
    Octet *p=packet+14;
    memset(p,0,20);
    p[0]=0x45;p[8]=50;p[9]=proto;put16(p+2,n+20);
    put32(p+12,src);put32(p+16,dst);
    put16(p+10,sum16(p,20,0));
    receive(packet,n+34);
}
static void dhcp_reply(int type){
    Octet *u=packet+34,*p=u+8;
    memset(u,0,308);
    put16(u,67);put16(u+2,68);put16(u+4,308);
    p[0]=2;p[1]=1;p[2]=6;put32(p+4,xid);put32(p+16,CLIENT);
    memcpy(p+28,mac,6);put32(p+236,0x63825363);
    Octet opts[]={53,1,type,54,4,10,0,0,1,1,4,255,255,255,0,3,4,10,0,0,1,
                  6,4,10,0,0,1,51,4,0,0,14,16,255};
    memcpy(p+240,opts,sizeof opts);
    ipv4_in(17,SERVER,0xffffffff,308);
}
static void arp_reply(void){
    assert(phase==ARP&&get16(last_frame+12)==0x806);
    assert(get32(last_frame+38)==SERVER);
    memcpy(packet,mac,6);memcpy(packet+6,their_mac,6);put16(packet+12,0x806);
    Octet *p=packet+14;
    put32(p,0x00010800);put16(p+4,0x0604);put16(p+6,2);
    memcpy(p+8,their_mac,6);put32(p+14,SERVER);
    memcpy(p+18,mac,6);put32(p+24,CLIENT);
    receive(packet,42);
}
static void dns_reply(void){
    assert(phase==RESOLVE&&get16(last_frame+36)==53);
    int n=get16(last_frame+38);
    Octet *u=packet+34,*p=u+8;
    memcpy(u,last_frame+34,n);
    put16(u,53);put16(u+2,local_port);put16(u+4,n+16);put16(u+6,0);
    put16(p+2,0x8180);put16(p+6,1);
    Octet answer[]={192,12,0,1,0,1,0,0,2,0,0,4,96,18,52,86};
    memcpy(u+n,answer,16);
    ipv4_in(17,SERVER,CLIENT,n+16);
}
static void tcp_reply(Addr sequence,int flags,const char *body){
    Octet *u=packet+34;
    int n=strlen(body)+20;
    memset(u,0,20);
    put16(u,80);put16(u+2,local_port);
    put32(u+4,sequence);put32(u+8,seq);
    u[12]=0x50;u[13]=flags;put16(u+14,8192);
    memcpy(u+20,body,n-20);
    put16(u+16,sum16(u,n,pseudo(REMOTE,CLIENT,n,6)));
    ipv4_in(6,REMOTE,CLIENT,n);
}
static void ping_test(void){
    net_init();
    assert(!frame_count);
    assert(!net_ping("bad\r\nHost:"));
    assert(net_ping("example.test"));
    assert(phase==DISCOVER&&frame_count==1);
    assert(!net_dns("example.test"));
    assert(get16(last_frame+34)==68&&get16(last_frame+36)==67);
    assert(!sum16(last_frame+14,20,0));
    assert(!sum16(last_frame+34,308,pseudo(0,0xffffffff,308,17)));
    dhcp_reply(2);
    assert(phase==REQUEST);
    dhcp_reply(5);
    assert(ip==CLIENT&&dns==SERVER&&mask==0xffffff00);
    assert(contains(net_config(),"10.0.0.16"));
    arp_reply();
    dns_reply();
    arp_reply();
    assert(phase==ECHO&&target==REMOTE&&last_frame[34]==8);
    Octet *u=packet+34;
    memcpy(u,last_frame+34,32);u[0]=0;
    ipv4_in(1,REMOTE,CLIENT,32);
    assert(phase==ECHO); /* stale checksum */
    ticks+=12;
    put16(u+2,0);put16(u+2,sum16(u,32,0));
    ipv4_in(1,REMOTE+1,CLIENT,32);
    assert(phase==ECHO); /* wrong source */
    ipv4_in(1,REMOTE,CLIENT,32);
    assert(phase==IDLE&&contains(report,"96.18.52.86")&&contains(report,"120 ms"));
    assert(net_dns("example.test"));
    arp_reply();dns_reply();
    assert(phase==IDLE&&contains(report,"example.test = 96.18.52.86"));
}
static void web_test(void){
    web_event(WEB,EV_OPEN,-1,1,0,512,336);
    web_event(WEB,EV_DRAW,0,0,0,512,336);
    assert(!start_request(BROWSE,"https://example.test/"));
    assert(!start_request(BROWSE,"http://example.test/\n"));
    navigate("http://example.test/doc/a");
    arp_reply();dns_reply();arp_reply();
    assert(phase==SYN&&last_frame[47]==2);
    tcp_reply(100,0x12,"");
    assert(phase==GET&&begins((char*)last_frame+54,"GET /doc/a HTTP/1.0"));
    tcp_reply(102,0x10,"wrong order");
    assert(!used);
    tcp_reply(101,0x10,"HTTP/1.0 200 OK\r\nContent-Type: text/html\r\n\r\n");
    tcp_reply(ack,0x11,"<head>hidden</head><p>Hello &amp; <a href='b'>world</a></p>");
    doc[dlen]=0;
    assert(phase==IDLE&&contains(message,"200"));
    assert(!strcmp(doc,"Hello & world\n")&&!strcmp(links[1],"http://example.test/doc/b"));
    web_event(WEB,EV_DRAW,0,0,0,512,336);
    web_event(WEB,EV_DOWN,90,40,1,512,336);
    assert(phase==ARP&&ieq(path,"/doc/b"));
    stop();
    copy(response,"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: text/plain\r\n\r\n3\r\nabc\r\n3\r\ndef\r\n0\r\n\r\n",sizeof response);
    used=strlen(response);render(0);
    assert(dlen==6&&equal(doc,"abcdef",6));
    home();
    web_event(WEB,EV_KEY,'e',0,0,512,336);
    assert(!strcmp(url,"e"));
    web_event(WEB,EV_KEY,8,0,0,512,336);
    assert(!*url);
}
static void malformed_test(void){
    char buf[128];
    Octet loop[]={192,0};
    assert(dns_name(loop,2,0,buf)==-1);
    ticks=0xffffff00;lease=ticks;
    assert(net_ping("96.18.52.86"));
    for(int i=0;i<4;i++){ticks+=201;net_tick();}
    assert(phase==IDLE&&contains(report,"timeout"));
    ticks=lease+expiry;net_tick();assert(!ip);
    fixed="bad";
    assert(!net_ping("example.test"));
    fixed="10.0.0.21";
    assert(net_ping("example.test")&&phase==ARP&&ip==0x0a000015);
    phase=IDLE;fixed="auto";
    assert(net_ping("example.test")&&phase==DISCOVER&&!ip);
    phase=IDLE;
    unsigned r=4711;
    for(int i=0;i<4096;i++){
        int len=i%513;
        for(int j=0;j<len;j++){r=r*1664525u+1013904223u;packet[j]=r>>24;}
        receive(packet,len);dns_name(packet,len,0,buf);
        dns_receive(packet,len);dhcp_receive(packet,len);
        memcpy(response,packet,len);response[len]=0;
        reset_doc();parse_text(response,1);layout(180);
    }
}
int main(void){
    ping_test();
    web_test();
    malformed_test();
    puts("Network checks passed (native packet fixtures, no device or network access).");
}
