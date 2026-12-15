#include "kernel.h"
// Native i386 applications. All pointers from CPL3 are checked before use.
#define STUBS 0xa00000u
#define END 0xc00000u
#define PSP 0x90000u
static const struct {const char*lib,*func;int bytes;} apis[]={
 {"kernel32.dll","ExitProcess",4},{"user32.dll","MessageBoxA",16},
 {"kernel32.dll","GetTickCount",0},{"kernel32.dll","GetStdHandle",4},
 {"kernel32.dll","WriteFile",20},{"kernel32.dll","GetCurrentProcessId",0},
 {"kernel32.dll","GetLastError",0},{"kernel32.dll","GetVersion",0},
 {"kernel32.dll","lstrlenA",4},{"kernel32.dll","GetModuleHandleA",4},
 {"kernel32.dll","GetCommandLineA",0},{"kernel32.dll","GetProcessHeap",0},
 {"kernel32.dll","HeapAlloc",12},{"kernel32.dll","HeapFree",12},
 {"ole32.dll","CoInitialize",4},{"ole32.dll","CoUninitialize",0},
 {"ole32.dll","CoGetMalloc",8},{"ole32.dll","CoTaskMemAlloc",4},
 {"ole32.dll","CoTaskMemRealloc",8},{"ole32.dll","CoTaskMemFree",4},
 {0,0,12},{0,0,4},{0,0,4},{0,0,8},{0,0,12},{0,0,8},{0,0,8},{0,0,8},{0,0,4}
};
static char lines[16][60],label[80];
static int row,col,key;
static volatile int changed;
static u32 alloc_at;
static int valid(u32 a,u32 n){return a>=0x400000&&a<END&&n<=END-a;}
static void put(u8 c){
 if(c==13){col=0;return;}
 if(c==8){if(col)lines[row][--col]=0;return;}
 if(c==10||col>=59){
  if(row==15){memmove(lines[0],lines[1],sizeof lines-sizeof lines[0]);memset(lines[15],0,60);}
  else row++;
  col=0;if(c==10)return;
 }
 lines[row][col++]=c?c:' ';
}
static void emit(const char*s){while(*s)put(*s++);changed=1;}
void native_output(const char*s){emit(s);}
static void message(u32 p){for(int i=0;i<512&&valid(p+i,1);i++){u8 c=*(u8*)(usize)(p+i);if(!c)break;put(c);}}
static u32 stub(u32 i){
 u32 addr=STUBS+16*i;
 u8*p=(u8*)(usize)addr;p[0]=0xb8;memcpy(p+1,&i,4);p[5]=0xcd;p[6]=128;p[7]=0xc2;p[8]=apis[i].bytes;p[9]=0;
 return addr;
}
#define OBJ (STUBS+512)
#define VT (OBJ+16)
typedef struct {u32 addr,room,len;} Block;
static Block blocks[512];
static u32 nb,refs,init;
static void reset_heap(void){alloc_at=STUBS+8192;nb=refs=init=0;}
static Block *block(u32 p){
 for(u32 i=0;i<nb;i++)if(blocks[i].addr==p&&blocks[i].len)return blocks+i;
 return NULL;
}
static u32 allocate(u32 len){
 if(!len)len=1;
 if(len>0x17e000)return 0;
 for(u32 i=0;i<nb;i++)if(!blocks[i].len&&len<=blocks[i].room){
  blocks[i].len=len;return blocks[i].addr;
 }
 if(nb==512||len>0xb80000-alloc_at)return 0;
 u32 addr=alloc_at,room=(len+15)&~15u;
 blocks[nb++]=(Block){addr,room,len};alloc_at+=room;return addr;
}
static int release(u32 p){
 Block*b=block(p);if(!b)return 0;b->len=0;
 while(nb&&!blocks[nb-1].len)alloc_at=blocks[--nb].addr;
 return 1;
}
static u32 resize(u32 p,u32 size){
 if(!p)return allocate(size);
 Block*b=block(p);if(!b)return 0;
 if(!size){release(p);return 0;}
 if(size<=b->room){b->len=size;return p;}
 u32 q=allocate(size);if(q){memcpy((void*)(usize)q,(void*)(usize)p,b->len);release(p);}
 return q;
}
static void store(u32 a,u32 v){memcpy((void*)(usize)a,&v,4);}
static u32 ole(u32 id,u32*a){
 const u32 badarg=0x80070057,badptr=0x80004003;
 if(id>=20&&a[1]!=OBJ)return badarg;
 switch(id){
  case 14:if(a[1])return badarg;return init++!=0;
  case 15:if(init)init--;return 0;
  case 16:
   if(a[1]!=1)return badarg;
   if(!valid(a[2],4))return badptr;
   store(OBJ,VT);for(int i=0;i<9;i++)store(VT+4*i,stub(20+i));
   store(a[2],OBJ);refs++;return 0;
  case 17:return allocate(a[1]);
  case 18:return resize(a[1],a[2]);
  case 19:release(a[1]);return 0;
  case 20:{
   if(!valid(a[2],16)||!valid(a[3],4))return badptr;
   u32 iid[4];memcpy(iid,(void*)(usize)a[2],16);store(a[3],0);
   if((iid[0]&&iid[0]!=2)||iid[1]||iid[2]!=0xc0||iid[3]!=0x46000000)return 0x80004002;
   store(a[3],OBJ);refs++;return 0;
  }
  case 21:return ++refs;
  case 22:return refs?--refs:0;
  case 23:return allocate(a[2]);
  case 24:return resize(a[2],a[3]);
  case 25:release(a[2]);return 0;
  case 26:{Block*b=block(a[2]);return b?b->len:~0u;}
  case 27:return block(a[2])!=NULL;
  case 28:return 0;
 }
 return badarg;
}
u32 pe_import(const char*dll,const char*name){
 for(u32 i=0;i<20;i++)if(ieq(dll,apis[i].lib)&&ieq(name,apis[i].func))return stub(i);
 return 0;
}
void native_syscall(Frame*f){
 if(ne_call(f))return;
 u32 id=f->eax,sp=f->user_sp;
 if(id>=sizeof apis/sizeof *apis||!valid(sp,4+apis[id].bytes)){user_stop(-1);return;}
 u32 args[6];memcpy(args,(void*)(usize)sp,4+apis[id].bytes);
 f->eax=0;
 switch(id){
  case 0:user_stop(2);break;
  case 1:message(args[3]);emit("\n");message(args[2]);emit("\n");f->eax=1;break;
  case 2:f->eax=ticks*10;break;
  case 3:f->eax=args[1]==(u32)-10?0:1;break;
  case 4:
   if(args[3]<=4096&&valid(args[2],args[3])&&valid(args[4],4)){
    for(u32 i=0;i<args[3];i++)put(*(u8*)(usize)(args[2]+i));
    memcpy((void*)(usize)args[4],args+3,4);changed=1;f->eax=1;
   }break;
  case 5:f->eax=1;break;
  case 7:f->eax=0xc0000004;break;
  case 8:while(f->eax<65536&&valid(args[1]+f->eax,1)&&*(u8*)(usize)(args[1]+f->eax))f->eax++;break;
  case 9:f->eax=args[1]?0:0x400000;break;
  case 10:f->eax=STUBS+4096;break;
  case 11:f->eax=1;break;
  case 12:
   if(args[1]==1){
    f->eax=allocate(args[3]);
    if(f->eax&&(args[2]&8))memset((void*)(usize)f->eax,0,args[3]);
   }break;
  case 13:f->eax=args[1]==1&&release(args[3]);break;
  default:if(id>=14)f->eax=ole(id,args);break;
 }
 changed=1;
}
// In VM86, the processor traps software INT instructions with IOPL zero.
// Only the DOS subset below is dispatched. No instruction interpreter.
int dos_interrupt(Frame*f){
 u32 ip=(f->cs<<4)+(u16)f->ip;
 if(ip<PSP||ip>=PSP+65535)return 0;
 u8*op=(u8*)(usize)ip;
 if(*op!=0xcd)return 0;
 u8 fn=(u8)(f->eax>>8);
 if(op[1]==0x20||(op[1]==0x21&&(fn==0x4c||fn==0)))user_stop(2);
 else if(op[1]==0x10&&fn==0x0e)put(f->eax);
 else if(op[1]==0x16&&(fn==0||fn==1)){
  if(fn==1){
   if(key){f->flags&=~64u;f->eax=key;}else f->flags|=64;
  }else{
   if(!key){user_stop(3);return 1;}
   f->eax=key;key=0;
  }
 }
 else if(op[1]==0x21){
  if(fn==1||fn==7||fn==8){
   if(!key){user_stop(3);return 1;}
   if(fn==1)put(key);
   f->eax=(f->eax&~255u)|key;key=0;
  }else if(fn==0x0b)f->eax=(f->eax&~255u)|(key?255:0);
  else if(fn==2)put(f->edx);
  else if(fn==9){
   u32 ds=((u32*)(f+1))[1]&65535;
   u32 p=ds*16+(u16)f->edx;
   for(int j=0;j<4096&&p>=PSP&&p<PSP+65536;j++,p++){
    u8 c=*(u8*)(usize)p;if(c=='$')break;put(c);
   }
   f->eax=(f->eax&~255u)|'$';
  }else if(fn==0x30){f->eax=7;f->ebx=f->ecx=0;}
  else return 0;
 }else return 0;
 f->ip=(u16)(f->ip+2);changed=1;return 1;
}
static u16 word16(const u8*p){return p[0]+256*p[1];}
static int mz(const u8*data,u32 n,u8*ram){
 if(n<28||word16(data)!=0x5a4d)return 0;
 u32 last=word16(data+2),pages=word16(data+4),relocs=word16(data+6);
 u32 hdr=16*word16(data+8),extra=16*word16(data+10),at=word16(data+24);
 u32 total=pages*512-(last?512-last:0);
 if(!pages||last>=512||hdr<28||total>n||hdr>=total||word16(data+26))return 0;
 if(relocs&&(at<28||at+relocs*4>hdr))return 0;
 u32 len=total-hdr;
 u32 cs=word16(data+22),ip=word16(data+20),ss=word16(data+14),sp=word16(data+16);
 if(cs*16+ip>=len||ss*16+(sp?sp:65536)>0xff00||len+extra>0xff00)return 0;
 if(n>=64&&hdr>=64){
  u32 e;memcpy(&e,data+60,4);
  if(e<=n-2&&(word16(data+e)==0x4550||word16(data+e)==0x454e||word16(data+e)==0x454c))return 0;
 }
 memcpy(ram+256,data+hdr,len);
 for(u32 j=0;j<relocs;j++,at+=4){
  u32 pos=word16(data+at)+16*word16(data+at+2);
  if(pos+2>len)return 0;
  u16 v=word16(ram+256+pos)+0x9010;
  memcpy(ram+256+pos,&v,2);
 }
 return com_start_task(0x9010+cs,ip,0x9010+ss,sp);
}
static void execute(int a){
 user_stop(0);
 memset(lines,0,sizeof lines);row=col=key=0;reset_heap();
 if(a<0||a>=MAX_FILES||!files[a].used||files[a].dir){emit("No program selected.");return;}
 copy(label,files[a].name,sizeof label);
 int n=strlen(label);
 #ifndef HOST
 ne_clear();
 memset((void*)0x400000,0,0x800000);memset((void*)PSP,0,65536);
 *(u16*)PSP=0x20cd;*(u16*)(PSP+2)=0xa000;*(u8*)(PSP+129)=13;
 if(n>=4&&ieq(label+n-4,".com")&&files[a].size>0){
  memcpy((void*)(PSP+256),fs_data(a),files[a].size);
  trace("VM86 / COM launch");com_start_task(0x9000,256,0x9000,0xfffe);return;
 }
 if(ne_load(fs_data(a),files[a].size))return;
 ne_clear();
 if(mz(fs_data(a),files[a].size,(u8*)PSP)){trace("VM86 / MZ launch");return;}
 u32 ip=pe_load(a,(u8*)0x400000);
 if(ip){
  copy((char*)STUBS+4096,label,80);
  *(u32*)0xbfffc0=pe_import("kernel32.dll","ExitProcess");
  if(user_start(ip))return;
 }
 #else
 (void)n;
 #endif
 emit("Unsupported program or import. See Trace Viewer.");
}
void native_event(EVENT_ARGS){
 static int last;
 if(ev==EV_OPEN){execute(a);last=-3;}
 if(ev==EV_CLOSE)user_stop(0);
 if(ev==EV_KEY&&a==27)close_app(id);
 else if(ev==EV_KEY&&a>0&&a<256){key=a;if(user_state==3)user_state=1;}
 if(ev==EV_TICK&&(last!=user_state||changed)){last=user_state;changed=0;dirty();}
 if(ev==EV_DRAW){
  rect(0,0,w,h-26,0x101820);
  for(int j=0;j<16;j++)text(9,4+j*16,lines[j],0xc4ffdb);
  text(7,h-21,label,BLACK);
  text(w-183,h-21,user_state==3?"Waiting for key":user_state==1?"Running":user_state==-1?"Fault / check Logs":user_state==2?"Exited":"Unable to start",BLACK);
 }
}
