/* Infinity 95 • Lagoon
 * Event-driven, single-request IPv4 client. DMA buffers use flat, identity-
 * mapped physical addresses. Frames on the wire are always in network order.
 */
#include "os.h"

typedef unsigned char Octet;
typedef unsigned short Word;
typedef unsigned int Addr;
#define N_COUNT(a) (sizeof(a) / sizeof(*(a)))
#define N_MIN(a,b) ((a)<(b)?(a):(b))
static Word get16(const Octet *p){return ((Word)p[0]<<8)|p[1];}
static Addr get32(const Octet *p){return ((Addr)get16(p)<<16)|get16(p+2);}
static void put16(Octet *p,Word i){p[0]=i>>8;p[1]=i;}
static void put32(Octet *p,Addr i){put16(p,i>>16);put16(p+2,i);}
static int equal(const void *a,const void *b,int n){
    const Octet *l=a,*r=b;
    while(n--) if(*l++!=*r++)return 0;
    return 1;
}
static Word sum16(const Octet *p,int n,Addr seed){
    while(n>=2){seed+=get16(p);p+=2;n-=2;}
    if(n)seed+=(Word)*p<<8;
    while(seed>>16) seed=(seed&65535)+(seed>>16);
    return (Word)~seed;
}

#define FRAME 1536
#define RING 8192
static Octet mac[6];
static const Octet bcast[6]={255,255,255,255,255,255};

static void receive(const Octet *p,int len);

#ifndef HOST
/* The RTL8139 uses an I/O BAR and four independent transmit buffers. With
 * WRAP set the NIC leaves a straddling frame contiguous in the spill area. */
static Octet rxcopy[FRAME];
static Octet ring[RING+16+2048] __attribute__((aligned(256)));
static Octet sendbuf[4][FRAME] __attribute__((aligned(256)));
static unsigned ri,ti;
static Word port;
static inline void nout8(Word p,Octet v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline void nout16(Word p,Word v){__asm__ volatile("outw %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline void nout32(Word p,Addr v){__asm__ volatile("outl %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline Octet nin8(Word p){Octet v;__asm__ volatile("inb %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
static inline Word nin16(Word p){Word v;__asm__ volatile("inw %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
static inline Addr nin32(Word p){Addr v;__asm__ volatile("inl %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
static Addr pciget(Addr cfg){nout32(0xcf8,cfg);return nin32(0xcfc);}
static int card_reset(void){
    ri=ti=0;
    nout8(port+0x37,0x10);
    unsigned count=200000;
    while(nin8(port+0x37)&0x10)if(!--count)return 0;
    nout16(port+0x3c,0); /* no IRQs */
    nout16(port+0x3e,0xffff);
    nout32(port+0x30,(Addr)ring);
    for(int i=0;i<4;++i)nout32(port+0x20+4*i,(Addr)sendbuf[i]);
    nout8(port+0x37,12);
    nout32(port+0x40,0x03000600);
    nout32(port+0x44,0xe68a); /* unrestricted FIFO, 8K ring, broadcast + own */
    nout16(port+0x38,0xfff0);
    return 1;
}
static int find_card(void){
    for(Addr dev=0;dev<65536;dev+=8){
        Addr cfg=0x80000000u|(dev<<8);
        if(pciget(cfg)!=0x813910ec)continue;
        Addr bar=pciget(cfg+16);
        if(!(bar&1)||bar<0x101||bar>0xff01)continue;
        port=bar&0xfffc;
        Word cmd=pciget(cfg+4);
        nout16(0xcfc,cmd|5);
        nout8(port+0x52,0); /* Config1, leave low-power mode */
        if(!card_reset())return 0;
        for(int i=0;i<6;++i)mac[i]=nin8(port+i);
        return !(mac[0]&1)&&!equal(mac,"\0\0\0\0\0\0",6);
    }
    return 0;
}
static void transmit(const Octet *buf,int len){
    if(len<14||len>FRAME)return;
    Word slot=port+0x10+4*ti;
    if(!(nin32(slot)&0x2000))return; /* Tx descriptor owned by NIC */
    memcpy(sendbuf[ti],buf,len);
    if(len<60){memset(sendbuf[ti]+len,0,60-len);len=60;}
    nout32(slot,(Addr)len|0x80000);
    ti=(ti+1)&3;
}
static int card_poll(void){
    Word irq=nin16(port+0x3e);
    if(irq==0xffff)return 0;
    if(irq)nout16(port+0x3e,irq);
    if(irq&0x8050)return card_reset();
    for(int budget=24;budget&&!(nin8(port+0x37)&1);--budget){
        const volatile Octet *hdr=ring+ri;
        Word bytes=hdr[2]|(hdr[3]<<8);
        if(bytes==0xfff0)break; /* DMA still active */
        if(bytes<18||bytes>FRAME||(hdr[0]&63)!=1)return card_reset();
        int n=bytes-4;
        memcpy(rxcopy,ring+ri+4,n);
        ri=(ri+bytes+7)&(RING-4);
        nout16(port+0x38,(Word)(ri-16));
        receive(rxcopy,n);
    }
    return 1;
}
#else
static int find_card(void){
#ifdef NET_TEST
    mac[0]=2;mac[5]=1;return 1;
#else
    return 0;
#endif
}
static int card_poll(void){(void)receive;return 1;}
static Octet last_frame[FRAME];
static int frame_count;
static void transmit(const Octet *buf,int len){memcpy(last_frame,buf,len);frame_count++;}
#endif

/* Each state has a bounded deadline. The desktop drives all I/O, including
 * retries, so even a dead link can't block a window or the command line. */
enum Stage {IDLE,DISCOVER,REQUEST,ARP,RESOLVE,ECHO,SYN,GET,READ};
enum Action {LOOKUP,PING,BROWSE};
static enum Stage phase,after_arp;
static enum Action job;
static int online,tries,manual;
static Addr ip,mask,router,dns,server,offered,lease,expiry;
static Addr target,hop,peer,xid,stamp,started,cookie,seq,ack,iss;
static Word local_port,ident;
static Octet remote[6],frame[FRAME];
static char message[160],host[128],path[384],url[512]="http://example.com/";
static char response[65537];
static int used,req_len;
static char request[640];

static void render(int partial);
static void note(const char *s){
    copy(message,s,sizeof message);
    trace(s);
    dirty();
}
static void finish(const char *s){
    phase=IDLE;
    note(s);
    if(job!=BROWSE)net_report(message);
}
static void ip_text(char *s,Addr a){
    fmt(s,16,"%u.%u.%u.%u",a>>24,(a>>16)&255,(a>>8)&255,a&255);
}
static Addr ipv4(const char *s){
    Addr addr=0;
    for(int i=0;i<4;i++){
        int val=0,n=0;
        while(*s>='0'&&*s<='9'){
            if(++n>3)return 0;
            val=val*10+(*s++-'0');
        }
        if(!n||val>255)return 0;
        addr=(addr<<8)|val;
        if(i<3&&*s++!='.')return 0;
    }
    return *s?0:addr;
}
static int valid(Addr a){return a>=0x01000000&&a<0xe0000000&&(a>>24)!=127;}
static void ethernet(const Octet *to,Word type){
    memcpy(frame,to,6);memcpy(frame+6,mac,6);put16(frame+12,type);
}
static void arp_send(int reply,const Octet *to,Addr addr){
    ethernet(reply?to:bcast,0x806);
    Octet *p=frame+14;
    put16(p,1);put16(p+2,0x800);put16(p+4,0x0604);put16(p+6,reply?2:1);
    memcpy(p+8,mac,6);put32(p+14,ip);
    if(reply)memcpy(p+18,to,6);else memset(p+18,0,6);
    put32(p+24,addr);transmit(frame,42);
}
static void send4(Addr dst,Octet proto,int len){
    ethernet(dst==0xffffffff?bcast:remote,0x800);
    Octet *p=frame+14;
    put16(p,0x4500);put16(p+2,20+len);put16(p+4,++ident);
    put16(p+6,0x4000);p[8]=64;p[9]=proto;put16(p+10,0);
    put32(p+12,ip);put32(p+16,dst);
    put16(p+10,sum16(p,20,0));
    transmit(frame,34+len);
}
static Addr pseudo(Addr from,Addr to,int len,int proto){
    return (from>>16)+(from&65535)+(to>>16)+(to&65535)+len+proto;
}
static void udp(Addr dst,Word src,Word dest,int length){
    Octet *p=frame+34;
    int n=length+8;
    put16(p,src);put16(p+2,dest);put16(p+4,n);put16(p+6,0);
    Word check=sum16(p,n,pseudo(ip,dst,n,17));
    put16(p+6,check?check:65535);
    send4(dst,17,n);
}
static void dhcp_send(void){
    Octet *p=frame+42;
    memset(p,0,300);
    p[0]=1;p[1]=1;p[2]=6;put32(p+4,xid);p[10]=128;
    memcpy(p+28,mac,6);put32(p+236,0x63825363);
    int i=240;
    p[i++]=53;p[i++]=1;p[i++]=phase==DISCOVER?1:3;
    if(phase==REQUEST){
        p[i++]=50;p[i++]=4;put32(p+i,offered);i+=4;
        p[i++]=54;p[i++]=4;put32(p+i,server);i+=4;
    }
    p[i++]=55;p[i++]=4;p[i++]=1;p[i++]=3;p[i++]=6;p[i++]=51;p[i]=255;
    udp(0xffffffff,68,67,300);
}
static void dns_send(void){
    Octet *p=frame+42;
    memset(p,0,12);
    put16(p,(Word)cookie);put16(p+2,256);put16(p+4,1);
    int i=12;
    for(const char *s=host;*s;){
        int k=i++;
        while(*s&&*s!='.')p[i++]=*s++;
        p[k]=i-k-1;
        if(*s)++s;
    }
    p[i++]=0;put16(p+i,1);put16(p+i+2,1);
    udp(dns,local_port,53,i+4);
}
static void echo_send(void){
    Octet *p=frame+34;
    memset(p,0,32);
    p[0]=8;put32(p+4,cookie);put32(p+8,stamp);
    memcpy(p+12,"Infinity 95",11);
    put16(p+2,sum16(p,32,0));send4(target,1,32);
}
static void tcp_send(int flags,Addr s,int bytes){
    Octet *p=frame+34;
    int h=(flags&2)?24:20;
    memset(p,0,h);
    put16(p,local_port);put16(p+2,80);put32(p+4,s);put32(p+8,ack);
    p[12]=h<<2;p[13]=flags;put16(p+14,4096);
    if(h==24){put16(p+20,0x0204);put16(p+22,1200);}
    if(bytes)memcpy(p+h,request,bytes);
    put16(p+16,sum16(p,h+bytes,pseudo(ip,target,h+bytes,6)));
    send4(target,6,h+bytes);
}
static void send_stage(void){
    stamp=ticks;
    switch(phase){
        case DISCOVER:case REQUEST:dhcp_send();break;
        case ARP:arp_send(0,0,hop);break;
        case RESOLVE:dns_send();break;
        case ECHO:echo_send();break;
        case SYN:tcp_send(2,iss,0);break;
        case GET:tcp_send(0x18,iss+1,req_len);break;
        case READ:tcp_send(0x10,seq,0);break;
        default:break;
    }
}
static void stage(enum Stage n){
    phase=n;tries=0;
    send_stage();
}
static void route(Addr a,enum Stage next){
    if(!valid(a)||a==ip){finish("Invalid or local address");return;}
    peer=a;
    hop=((ip^a)&mask)?router:a;
    if(!valid(hop)){finish("No gateway for this address");return;}
    after_arp=next;
    note("Locating next hop...");
    stage(ARP);
}
static void resolved(Addr a){
    char dotted[16],out[160];
    if(!valid(a)){finish("No usable IPv4 address");return;}
    target=a;
    if(job==LOOKUP){
        ip_text(dotted,target);
        fmt(out,sizeof out,"%s = %s",host,dotted);finish(out);
    }else{
        iss=cookie^ticks;
        seq=iss+1;ack=0;
        route(target,job==PING?ECHO:SYN);
    }
}
static void ready(void){
    Addr literal=ipv4(host);
    if(literal)resolved(literal);
    else if(valid(dns))route(dns,RESOLVE);
    else finish("DHCP supplied no name server");
}
static void dhcp_receive(const Octet *p,int n){
    if(n<241||p[0]!=2||p[1]!=1||p[2]!=6||get32(p+4)!=xid||
       !equal(p+28,mac,6)||get32(p+236)!=0x63825363)return;
    Addr m=0,r=0,d=0,srv=0,time=0,a=get32(p+16);
    int kind=0;
    for(int i=240;i<n;){
        int opt=p[i++];
        if(!opt)continue;
        if(opt==255)break;
        if(i==n)return;
        int k=p[i++];
        if(i+k>n)return;
        if(opt==53&&k==1)kind=p[i];
        if(k>=4)switch(opt){
            case 1:m=get32(p+i);break;
            case 3:r=get32(p+i);break;
            case 6:d=get32(p+i);break;
            case 51:time=get32(p+i);break;
            case 54:srv=get32(p+i);break;
        }
        i+=k;
    }
    if(!valid(srv))return;
    if(kind==2&&phase==DISCOVER&&valid(a)){
        offered=a;server=srv;
        stage(REQUEST);
    }else if(phase==REQUEST&&srv==server){
        if(kind==6){finish("DHCP lease rejected");return;}
        if(kind!=5||a!=offered||!m||((~m)&((~m)+1))||!time)return;
        mask=m;ip=a;dns=d;router=r;
        lease=ticks;expiry=N_MIN(time,86400u)*100;
        ready();
    }
}
/* Unpack DNS names with a strict bound even on cyclic pointer chains. */
static int dns_name(const Octet *p,int n,int at,char *out){
    int resume=0,len=0;
    for(int count=0;count<128&&at<n;count++){
        int k=p[at++];
        if(!k){
            out[len]=0;
            return resume?resume:at;
        }
        if((k&192)==192){
            if(at==n)return -1;
            if(!resume)resume=at+1;
            at=((k&63)<<8)|p[at];continue;
        }
        if(k>63||at+k>n||len+k+1>=128)return -1;
        if(len)out[len++]='.';
        while(k--){
            Octet ch=p[at++];
            if(ch<33||ch>=127||ch=='.')return -1;
            out[len++]=ch;
        }
    }
    return -1;
}
static void dns_receive(const Octet *p,int n){
    if(n<12||get16(p)!=(Word)cookie||(p[2]&0xfa)!=0x80||get16(p+4)!=1)return;
    char name[128],want[128];
    int i=dns_name(p,n,12,want);
    if(i<0||i+4>n||!ieq(want,host)||get32(p+i)!=0x00010001)return;
    if(p[3]&15){finish("DNS lookup failed");return;}
    i+=4;
    for(int j=0;j<get16(p+6);j++){
        i=dns_name(p,n,i,name);
        if(i<0||i+10>n)return;
        int type=get16(p+i),classid=get16(p+i+2),len=get16(p+i+8);
        i+=10;if(i+len>n)return;
        if(classid==1&&ieq(name,want)){
            if(type==1&&len==4){resolved(get32(p+i));return;}
            if(type==5&&dns_name(p,n,i,want)!=i+len)return;
        }
        i+=len;
    }
    finish("No IPv4 record in DNS reply");
}

static void tcp_receive(const Octet *p,int n){
    if(n<20||get16(p)!=80||get16(p+2)!=local_port||sum16(p,n,pseudo(target,ip,n,6)))return;
    int head=(p[12]>>4)*4,flags=p[13];
    Addr s=get32(p+4),a=get32(p+8);
    if(head<20||head>n||!(flags&16))return;
    if((flags&4)&&a==seq&&(phase==SYN||s==ack)){finish("Connection reset");return;}
    if(phase==SYN){
        if((flags&7)!=2||a!=seq)return;
        ack=s+1;
        seq+=req_len;
        note("Sending HTTP request...");
        stage(GET);return;
    }
    if(a!=seq||(flags&6))return;
    if(phase==GET){phase=READ;stamp=ticks;tries=0;}
    if(s!=ack){tcp_send(0x10,seq,0);return;}
    int bytes=n-head;
    if(bytes){
        int room=(int)sizeof(response)-1-used;
        int take=N_MIN(bytes,room);
        memcpy(response+used,p+head,take);used+=take;ack+=bytes;
        stamp=ticks;tries=0;
        if(bytes>room){
            tcp_send(0x14,seq,0);
            render(1);return;
        }
    }
    if(flags&1){
        /* Acknowledge peer FIN then close our half immediately. */
        ack++;tcp_send(0x11,seq,0);
        render(0);
    }else if(bytes)tcp_send(0x10,seq,0);
}
static void receive(const Octet *p,int len){
    if(len<14||(!equal(p,mac,6)&&!equal(p,bcast,6)))return;
    const Octet *q=p+14;
    if(get16(p+12)==0x806&&ip&&len>=42&&get32(q)==0x00010800&&
       get16(q+4)==0x0604&&get32(q+24)==ip&&equal(q+8,p+6,6)&&!(p[6]&1)){
        Addr from=get32(q+14);
        if(get16(q+6)==1&&valid(from))arp_send(1,q+8,from);
        if(get16(q+6)==2&&phase==ARP&&from==hop&&equal(q+18,mac,6)){
            memcpy(remote,q+8,6);
            note(after_arp==RESOLVE?"Resolving name...":after_arp==ECHO?"Waiting for reply...":"Connecting to port 80...");
            stage(after_arp);
        }
        return;
    }
    if(phase==IDLE||len<34||get16(p+12)!=0x800||q[0]!=0x45||
       sum16(q,20,0)||(get16(q+6)&0xbfff))return;
    int n=get16(q+2)-20;
    if(n<8||n>len-34)return;
    Addr from=get32(q+12),to=get32(q+16);
    if(ip&&(to!=ip||from!=peer))return;
    const Octet *payload=q+20;
    if(q[9]==17){
        int l=get16(payload+4);
        if(l<8||l!=n||(get16(payload+6)&&sum16(payload,l,pseudo(from,to,l,17))))return;
        if((phase==DISCOVER||phase==REQUEST)&&get16(payload)==67&&get16(payload+2)==68)
            dhcp_receive(payload+8,n-8);
        if(phase==RESOLVE&&from==dns&&get16(payload)==53&&get16(payload+2)==local_port)
            dns_receive(payload+8,n-8);
    }else if(q[9]==1&&phase==ECHO&&n==32&&get16(payload)==0&&
             !sum16(payload,n,0)&&get32(payload+4)==cookie&&get32(payload+8)==stamp&&
             equal(payload+12,"Infinity 95",11)){
        char dotted[16],out[96];ip_text(dotted,target);
        fmt(out,sizeof out,"Reply from %s  %u ms  TTL %u",dotted,(ticks-stamp)*10,q[8]);
        finish(out);
    }else if(q[9]==6&&phase>=SYN)tcp_receive(payload,n);
}
void net_init(void){
    online=find_card();
    phase=IDLE;ip=0;
    cookie=get32(mac+2)^ticks^0x4e459513;
    note(online?"RTL8139 ready. DHCP on first request.":"No supported RTL8139 network card");
}
void net_tick(void){
    if(!online)return;
    if(ip&&!manual&&ticks-lease>=expiry){
        ip=0;
        if(phase!=IDLE)finish("DHCP lease expired");
    }
    if(!card_poll()){
        online=0;ip=0;
        if(phase==IDLE)note("Network card unavailable");
        else finish("Network card unavailable");
        return;
    }
    if(phase==IDLE)return;
    if(ticks-started>3000||ticks-stamp>200){
        if(++tries<4&&ticks-started<=3000)send_stage();
        else if(phase==READ&&used){tcp_send(0x14,seq,0);render(1);}
        else{
            static const char *reason[]={"Idle","DHCP timeout","DHCP timeout","ARP timeout",
                                         "DNS timeout","Ping timeout","TCP timeout","GET timeout","Read timeout"};
            finish(reason[phase]);
        }
    }
}
const char *net_status(void){return message;}
const char *net_config(void){
    static char info[160];
    if(!online)return "RTL8139 unavailable";
    if(!ip)return "RTL8139. DHCP on first network request.";
    char a[16],m[16],r[16],d[16];
    ip_text(a,ip);ip_text(m,mask);ip_text(r,router);ip_text(d,dns);
    fmt(info,sizeof info,"RTL8139  IP %s  Mask %s  Gateway %s  DNS %s",a,m,r,d);
    return info;
}
static int lower(int c){return c>='A'&&c<='Z'?c+32:c;}
static int begins(const char *s,const char *prefix){
    while(*prefix)if(lower(*s++)!=lower(*prefix++))return 0;
    return 1;
}
/* An administrator may reserve an address on a LAN with no DHCP server.
 * Recheck all four fields as one unit before the next outbound request. */
static int configure(void){
    const char *fixed=reg_get("Net.IP");
    if(!*fixed||ieq(fixed,"auto")){
        if(manual){ip=0;manual=0;}
        return 1;
    }
    Addr a=ipv4(fixed),m=ipv4(reg_get("Net.Mask"));
    const char *gw=reg_get("Net.Gateway"),*ns=reg_get("Net.DNS");
    Addr r=ipv4(gw),d=ipv4(ns);
    if(!valid(a)||!m||((~m)&((~m)+1))||!(a&~m)||(a&~m)==~m||
       (*gw&&(!valid(r)||r==a||((r^a)&m)))||(*ns&&!valid(d))){
        note("Check Net.IP, Net.Mask, Net.Gateway and Net.DNS");return 0;
    }
    manual=1;ip=a;mask=m;router=r;dns=d;
    return 1;
}
static int start_request(enum Action kind,const char *s){
    if(!online){note("No supported RTL8139 network card");return 0;}
    if(phase!=IDLE){note("Network busy. One request at a time.");return 0;}
    if(kind==BROWSE&&begins(s,"http://"))s+=7;
    if(begins(s,"https://")){note("HTTPS needs TLS. Only http:// is supported.");return 0;}
    int len=0,k=0;
    while(*s&&*s!='/'){
        int c=lower(*s++);
        if(c=='.'&&k>0)k=0;
        else if((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-')k++;
        else goto invalid;
        if(k>63||len>=(int)sizeof host-1)goto invalid;
        host[len++]=c;
    }
    if(!k||(*s&&kind!=BROWSE))goto invalid;
    host[len]=0;
    if(kind==BROWSE){
        int n=0;
        if(!*s)s="/";
        while(*s&&*s!='#'){
            if(n>=(int)sizeof path-1||*s<=32||*s>=127)goto invalid;
            path[n++]=*s++;
        }
        path[n]=0;
        fmt(request,sizeof request,"GET %s HTTP/1.0\r\nHost: %s\r\nAccept: text/plain, text/html\r\nConnection: close\r\n\r\n",path,host);
        req_len=strlen(request);
        if(req_len>536)goto invalid;
        used=0;
    }
    if(!configure())return 0;
    job=kind;
    started=ticks;
    cookie=cookie*1664525u+1013904223u+started;
    local_port=49152+(cookie>>18);
    xid=cookie^0x5095cafe;
    if(ip)ready();
    else{note("Requesting DHCP lease...");stage(DISCOVER);}
    return 1;
invalid:
    note("Invalid address. Use a host name or IPv4 address.");return 0;
}
int net_ping(const char *s){return start_request(PING,s);}
int net_dns(const char *s){return start_request(LOOKUP,s);}

/* Text-only HTTP viewer. Untrusted bytes are only ever used as characters.
 * No active content, external resources, automatic navigation, or cookies. */
static char doc[65537],links[64][512],current[512],previous[512],pending[512];
static Octet tags[65537];
static int dlen,nlinks,top,rows,cols,starts[65538],focus=1,selected=1,cursor=19;
static void emit(char ch,int tag){
    if(dlen>=65536)return;
    doc[dlen]=ch;tags[dlen++]=tag;
}
static void newline(void){if(dlen&&doc[dlen-1]!='\n')emit('\n',0);}
static int add_link(const char *s,int n){
    if(!n||n>=480||nlinks==63||*s=='#')return 0;
    char dest[512],prefix[512];
    memcpy(dest,s,n);dest[n]=0;
    if(begins(dest,"http://")||begins(dest,"https://"))prefix[0]=0;
    else if(begins(dest,"//"))copy(prefix,"http:",sizeof prefix);
    else if(*dest=='/')fmt(prefix,sizeof prefix,"http://%s",host);
    else{
        copy(prefix,path,sizeof prefix);
        int end=strlen(prefix);
        while(end&&prefix[end-1]!='/')--end;
        prefix[end]=0;
        char base[512];
        fmt(base,sizeof base,"http://%s%s",host,prefix);
        copy(prefix,base,sizeof prefix);
    }
    if(strlen(prefix)+strlen(dest)>=512)return 0;
    ++nlinks;fmt(links[nlinks],512,"%s%s",prefix,dest);
    return nlinks;
}
static int anchor(const char *attrs){
    while(*attrs){
        if(*attrs<=32){attrs++;continue;}
        int name=begins(attrs,"href");
        while(*attrs&&*attrs!='='&&*attrs>32)attrs++;
        while(*attrs&&*attrs<=32)attrs++;
        if(*attrs!='=')continue;
        ++attrs;while(*attrs&&*attrs<=32)attrs++;
        char quote=(*attrs=='\''||*attrs=='"')?*attrs++:0;
        const char *s=attrs;
        while(*attrs&&(quote?*attrs!=quote:*attrs>32))attrs++;
        if(name)return add_link(s,attrs-s);
        if(*attrs)++attrs;
    }
    return 0;
}
static void parse_text(const char *p,int html){
    int space=0,hidden=0,link=0;
    while(*p){
        if(html&&*p=='<'){
            const char *tag=++p;
            while(*p&&*p!='>')p++;
            if(!*p)break;
            int len=p-tag;p++;
            if(len>=1024)continue;
            char t[1024];
            memcpy(t,tag,len);t[len]=0;
            int i=0;while(t[i]>32)i++;
            if(t[i])t[i++]=0;
            if(ieq(t,"/script")||ieq(t,"/style")||ieq(t,"/head"))hidden=0;
            else if(ieq(t,"script")||ieq(t,"style")||ieq(t,"head"))hidden=1;
            if(hidden)continue;
            if(ieq(t,"a"))link=anchor(t+i);
            if(ieq(t,"/a"))link=0;
            if(ieq(t,"br")||ieq(t,"br/")||ieq(t,"p")||ieq(t,"/p")||ieq(t,"li")||
               ieq(t,"div")||ieq(t,"tr")||ieq(t,"hr")||ieq(t,"/div")||
               (lower(t[0])=='h'&&t[1]>='1'&&t[1]<='6')||begins(t,"/h")){
                newline();space=0;
            }
            continue;
        }
        if(hidden){++p;continue;}
        int ch=(Octet)*p++;
        if(html&&ch=='&'){
            if(begins(p,"amp;")){ch='&';p+=4;}
            else if(begins(p,"lt;")){ch='<';p+=3;}
            else if(begins(p,"gt;")){ch='>';p+=3;}
            else if(begins(p,"quot;")){ch='"';p+=5;}
            else if(begins(p,"nbsp;")){ch=' ';p+=5;}
        }
        if(!html&&ch=='\n'){emit('\n',0);continue;}
        if(ch=='\r')continue;
        if(ch<=32){
            if(html)space=1;else emit(' ',0);
            continue;
        }
        if(space&&dlen&&doc[dlen-1]!='\n')emit(' ',0);
        space=0;
        if(ch>=128){while(((Octet)*p&192)==128)p++;ch='?';}
        emit(ch,link);
    }
}
static char *line_end(char *s){
    while(*s&&*s!='\n')s++;
    if(!*s)return NULL;
    if(s[-1]=='\r')s[-1]=0;
    *s++=0;return s;
}
static int unchunk(char *body){
    char *to=body,*p=body;
    for(;;){
        char *data=line_end(p);if(!data)return 0;
        unsigned len=0;
        if(!*p)return 0;
        for(;*p&&*p!=';';p++){
            int c=lower(*p);
            if(c>='0'&&c<='9')c-='0';
            else if(c>='a'&&c<='f')c=c-'a'+10;
            else return 0;
            len=len*16+c;if(len>65536)return 0;
        }
        if(!len){*to=0;return 1;}
        if(len+2>(unsigned)(response+used-data))return 0;
        if(data[len]!='\r'||data[len+1]!='\n')return 0;
        memmove(to,data,len);to+=len;p=data+len+2;
    }
}
static void reset_doc(void){
    top=dlen=nlinks=cols=0;
}
static void render(int partial){
    response[used]=0;
    if((int)strlen(response)!=used||!begins(response,"HTTP/1.")||used<13){
        finish("Expected a plain HTTP text response");return;
    }
    int html=1,chunked=0,code=0,declared=-1;
    for(int i=9;i<=11;++i){
        if(response[i]<'0'||response[i]>'9'){finish("Bad HTTP status");return;}
        code=code*10+response[i]-'0';
    }
    char *p=line_end(response),*location=NULL;
    while(p){
        char *s=p;p=line_end(p);
        if(!*s)break;
        char *v=s;
        while(*v&&*v!=':')v++;
        if(!*v)continue;
        *v++=0;
        while(*v==' '||*v=='\t')v++;
        if(ieq(s,"Content-Type")){
            if(begins(v,"text/plain"))html=0;
            else if(!begins(v,"text/html")){finish("Only HTML and plain text supported");return;}
        }
        if(ieq(s,"Transfer-Encoding")&&ieq(v,"chunked"))chunked=1;
        if(ieq(s,"Content-Encoding")&&!ieq(v,"identity")){
            finish("Compressed response unsupported");return;
        }
        if(ieq(s,"Location"))location=v;
        if(ieq(s,"Content-Length")){
            declared=0;
            while(*v>='0'&&*v<='9'&&declared<=65536)declared=declared*10+*v++-'0';
        }
    }
    if(!p){finish("Incomplete HTTP headers");return;}
    if(chunked&&!unchunk(p)){finish("Incomplete chunked response");return;}
    if(!chunked&&declared>=0&&declared!=(int)strlen(p))partial=1;
    reset_doc();
    if(location){
        int tag=add_link(location,strlen(location));
        parse_text("Redirect to ",0);
        while(*location)emit(*location++,tag);
        newline();
    }
    parse_text(p,html);
    copy(previous,current,512);copy(current,pending,512);copy(url,current,512);
    cursor=strlen(url);focus=0;
    char out[128];
    fmt(out,sizeof out,"HTTP %d   %d bytes%s",code,used,partial?"   Partial page":"");
    finish(out);
}
static void home(void){
    reset_doc();
    parse_text("LAGOON    /    Infinity 95\n\n"
               "Type an HTTP address above and press Enter.\n"
               "Underlined links open in this window.\n\n"
               "Try  ",0);
    parse_text("<a href='http://example.com/'>example.com</a>",1);
    parse_text("\n\nOnly plain HTTP is supported. Traffic is unencrypted.\n"
               "Use a trusted network and avoid private information.\n"
               "Scripts, images and stylesheets are skipped.\n\n"
               "Ctrl+L    Address       F5      Refresh\n"
               "Esc       Stop          PgDn    Scroll",0);
    if(ip){
        char local[16];ip_text(local,ip);
        parse_text("\n\nLocal address    ",0);parse_text(local,0);
    }
    current[0]=0;
    cursor=strlen(url);selected=focus=1;
}
static void navigate(const char *dest){
    if(!*dest){home();return;}
    if(start_request(BROWSE,dest)){
        copy(pending,dest,sizeof pending);
        focus=selected=0;
    }
}
static void stop(void){
    if(phase!=IDLE&&job==BROWSE){
        if(phase==GET||phase==READ)tcp_send(0x14,seq,0);
        finish("Stopped");
    }
}
static void layout(int w){
    int width=(w-38)/8;
    if(width<1)width=1;
    if(width==cols)return;
    cols=width;
    rows=0;
    for(int i=0;i<dlen;){
        starts[rows++]=i;
        int at=i,last=-1;
        while(i<dlen&&doc[i]!='\n'&&i-at<cols){if(doc[i]==' ')last=i;i++;}
        if(i<dlen&&doc[i]=='\n')++i;
        else if(i<dlen&&last>at)i=last+1;
    }
    starts[rows]=dlen;
}
static int address_offset(int w){
    int off=cursor-(w-166)/8;
    return focus&&off>0?off:0;
}
static void draw_web(int w,int h,int lines,int limit){
    button(3,4,44,24,"Back",0);button(50,4,44,24,"Home",0);
    bevel(98,4,w-152,24,1);
    int offset=address_offset(w);
    clip(100,6,w-156,20);
    rect(100,6,w-156,20,focus&&selected?NAVY:WHITE);
    text(103,8,url+offset,focus&&selected?WHITE:BLACK);
    if(focus&&!selected)rect(103+8*(cursor-offset),8,1,16,BLACK);
    clip(0,0,w,h);
    button(w-50,4,46,24,phase!=IDLE&&job==BROWSE?"Stop":"Go",0);
    bevel(3,32,w-6,h-59,1);
    rect(5,34,w-28,h-63,WHITE);
    for(int r=0;r<lines&&r+top<rows;r++){
        int row=r+top;
        for(int i=starts[row];i<starts[row+1];i++){
            if(doc[i]=='\n')continue;
            int x=10+(i-starts[row])*8,y=38+r*16;
            int color=tags[i]?0x0000b0:0x16202c;
            glyph(x,y,doc[i],color);
            if(tags[i])rect(x,y+15,8,1,color);
        }
    }
    button(w-22,34,17,18,"^",0);button(w-22,h-47,17,18,"v",0);
    int track=h-99,knob=limit?track*lines/rows:track;
    if(knob<10)knob=10;
    bevel(w-22,52+(limit?(track-knob)*top/limit:0),17,knob,0);
    bevel(3,h-24,w-6,21,1);
    text(8,h-21,message,BLACK);
}
void web_event(EVENT_ARGS){
    (void)id;(void)c;
    if(ev==EV_OPEN){if(!dlen)home();return;}
    if(ev==EV_CLOSE){stop();return;}
    if(ev==EV_TICK||ev==EV_UP||ev==EV_MOVE)return;
    if(w<180||h<120)return;
    layout(w);
    int lines=(h-70)/16;if(lines<1)lines=1;
    int limit=rows>lines?rows-lines:0;
    if(top>limit)top=limit;
    if(top<0)top=0;
    if(ev==EV_DRAW){draw_web(w,h,lines,limit);return;}
    if(ev==EV_WHEEL)top+=a;
    if(ev==EV_KEY){
        int n=strlen(url);
        if(a==27)stop();
        else if(a=='l'&&(b&CTRL)){selected=focus=1;cursor=n;}
        else if(a==K_F5||a==13||a==10)navigate(url);
        else if(a==K_UP)top--;
        else if(a==K_DOWN)top++;
        else if(a==K_PGUP)top-=lines;
        else if(a==K_PGDN)top+=lines;
        else if(focus){
            if(a=='a'&&(b&CTRL)){selected=1;return;}
            if(selected&&(a==8||a==K_DEL||(a>=32&&a<=126))){url[0]=0;cursor=n=0;}
            selected=0;
            if(a==K_HOME)cursor=0;
            else if(a==K_END)cursor=n;
            else if(a==K_LEFT&&cursor)cursor--;
            else if(a==K_RIGHT&&cursor<n)cursor++;
            else if(a==8&&cursor){memmove(url+cursor-1,url+cursor,n-cursor+1);cursor--;}
            else if(a==K_DEL&&cursor<n)memmove(url+cursor,url+cursor+1,n-cursor);
            else if(a>=32&&a<=126&&n<511){
                memmove(url+cursor+1,url+cursor,n-cursor+1);url[cursor++]=a;
            }
        }else if(a==K_HOME)top=0;
        else if(a==K_END)top=limit;
    }
    if(ev==EV_DOWN){
        if(b<32){
            if(a<48){if(*previous)navigate(previous);else home();}
            else if(a<96)home();
            else if(a<w-52){
                if(!focus){selected=focus=1;cursor=strlen(url);}
                else{
                    selected=0;
                    int at=(a-99)/8+address_offset(w);
                    cursor=N_MIN(at,(int)strlen(url));
                }
            }else if(phase!=IDLE&&job==BROWSE)stop();
            else navigate(url);
        }else if(a>=w-23&&b<h-29){
            if(b<52)top--;else if(b>=h-47)top++;
            else top=limit*(b-52)/(h-99);
        }else{
            focus=selected=0;
            int row=top+(b-38)/16;
            if(row<rows&&a>=10&&b>=38&&b<h-29){
                int pos=starts[row]+(a-10)/8;
                if(pos<starts[row+1]&&tags[pos])navigate(links[tags[pos]]);
            }
        }
    }
    dirty();
}
