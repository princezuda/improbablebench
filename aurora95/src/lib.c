#include "os.h"
void *memset(void *p,int c,usize n){u8*d=p;while(n--)*d++=c;return p;}
void *memcpy(void *p,const void*s,usize n){u8*d=p;const u8*q=s;while(n--)*d++=*q++;return p;}
void *memmove(void*p,const void*s,usize n){u8*d=p;const u8*q=s;if((usize)d<=(usize)q)return memcpy(p,s,n);while(n){--n;d[n]=q[n];}return p;}
int memcmp(const void*a,const void*b,usize n){const u8*x=a,*y=b;while(n--){if(*x!=*y)return *x-*y;++x;++y;}return 0;}
usize strlen(const char*s){usize i=0;while(s[i])i++;return i;}
int strcmp(const char*a,const char*b){while(*a&&*a==*b){a++;b++;}return (u8)*a-(u8)*b;}
static int fold(int c){return c>='a'&&c<='z'?c-32:c;}
int ieq(const char*a,const char*b){while(*a&&fold(*a)==fold(*b)){++a;++b;}return fold(*a)==fold(*b);}
int contains(const char*s,const char*t){if(!*t)return 1;for(;*s;s++){int i=0;while(t[i]&&fold(s[i])==fold(t[i]))++i;if(!t[i])return 1;}return 0;}
void copy(char*d,const char*s,int cap){if(cap<=0)return;int n=0;while(n<cap-1&&s[n])n++;memmove(d,s,n);d[n]=0;}
void fmt(char*d,int cap,const char*f,...){
 if(cap<=0)return;
 __builtin_va_list args;__builtin_va_start(args,f);
 int n=0;
 #define PUT(x) do{if(n<cap-1)d[n++]=(x);}while(0)
 while(*f&&n<cap-1){
  if(*f!='%'){d[n++]=*f++;continue;}
  f++;int zero=*f=='0',width=0;while(*f>='0'&&*f<='9'){if(width<1000)width=width*10+*f-'0';f++;}
  if(!*f)break;
  char k=*f++;
  if(k=='s'){const char*s=__builtin_va_arg(args,const char*);if(!s)s="(null)";while(*s&&n<cap-1)d[n++]=*s++;}
  else if(k=='c'){int c=__builtin_va_arg(args,int);PUT(c);}
  else if(k=='x'||k=='X'||k=='u'||k=='d'){
   u32 v=__builtin_va_arg(args,u32);int base=(k=='x'||k=='X')?16:10;
   if(k=='d'&&(i32)v<0){PUT('-');v=0-v;width--;}
   char buf[16];int j=0;
   do{buf[j++]="0123456789ABCDEF"[v%base];v/=base;}while(v);
   while(width-->j)PUT(zero?'0':' ');
   while(j&&n<cap-1)d[n++]=buf[--j];
  }else PUT(k);
 }
 d[n]=0;__builtin_va_end(args);
}
