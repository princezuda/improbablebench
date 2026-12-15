// Infinity BASIC. A direct-to-bytecode compiler and a bounded cooperative VM.
#include "os.h"

enum {
  OPS=3000, POOL=2048, VARS=128, STACK=64, TEXT=96, ARRAYS=8, ITEMS=1024,
  NAMES=128, BLOCKS=32, IDENT=24
};
enum {
  INTEGER, STRING, LOAD, STORE, GET, PUT, KEY, RANDOM, CLOCK,
  NEG, NOT_, LEN_, CHR_, ASC_, STR_, VAL_, ABS_, SGN_, UPPER, LOWER,
  ADD, SUB, MUL, DIV, MOD, EQ, NE, LT, LE, GT, GE, AND_, OR_, XOR_,
  LEFT_, RIGHT_, MID_, POINT_, EMIT, PROMPT, COLOR_, AT, CLEAR,
  DOT, SEGMENT, BOX, SOLID, RING, TONE, DELAY, SEED, PALETTE,
  JMP, JZ, JNZ, CALL, RET, LOAD_TEXT, SQRT_, POW_, FILL, HALT
};
typedef struct { unsigned char op, a; unsigned short lineno; int v; } Ins;
typedef struct { unsigned magic, count; char literals[POOL]; Ins code[OPS]; } Program;
#define SIGNATURE 0x31423949u
#define HEADER (sizeof(Program)-sizeof(Ins)*OPS)
static Program prog;
static char err[80];
static int errline;
static int slen(const char *s){int n=0; while(s[n]) n++; return n;}
static int same(const char *a,const char *b){while(*a && *a==*b) a++,b++; return *a==*b;}
static char upper(char c){return c>='a'&&c<='z'?c-32:c;}
static int decimal(const char *s){
    while(*s==' ') s++;
    int minus=*s=='-'; if(minus||*s=='+')s++;
    unsigned v=0; while(*s>='0'&&*s<='9') v=v*10+(*s++-'0');
    return (int)(minus?-v:v);
}
static void digits(char *dst,int v){
    unsigned n=v<0?0u-(unsigned)v:(unsigned)v;
    char tmp[12]; int i=0;
    if(v<0)*dst++='-';
    do {tmp[i++]='0'+n%10; n/=10;} while(n);
    while(i)*dst++=tmp[--i];
    *dst=0;
}
static void fail(int lineno,const char *s){if(!err[0]){errline=lineno;copy(err,s,sizeof err);}}

// Scanner. Each physical line is significant.
enum { FINAL=256, EOL, NAME, NUMBER, QUOTE, LESS_EQ, MORE_EQ, UNEQUAL };
static const char *src;
static char token[TEXT];
static int lineno, tok, pool, depth;
static void bad(const char *s){fail(lineno,s);}
static int digit(char c){return c>='0'&&c<='9';}
static int alpha(char c){return (upper(c)>='A'&&upper(c)<='Z')||c=='_';}
static void next(void){
    int n=0;
    if(tok==EOL)lineno++;
    while(*src==' '||*src=='\t'||*src=='\r')src++;
    if(*src=='\'')while(*src&&*src!='\n')src++;
    tok=(unsigned char)*src; token[0]=0;
    if(!tok){tok=FINAL;return;}
    if(tok=='"'){
        tok=QUOTE;src++;
        while(*src&&*src!='\n'){
            if(*src=='"'){src++;if(*src!='"'){token[n]=0;return;}}
            if(n<TEXT-1)token[n++]=*src;else bad("String too long");
            src++;
        }
        bad("Unclosed string");
    }else if(alpha(tok)||digit(tok)){
        tok=digit(tok)?NUMBER:NAME;
        while(digit(*src)||(tok==NAME&&alpha(*src))){
            if(n<IDENT-2)token[n++]=upper(*src);else bad("Name or number too long");
            src++;
        }
        if(tok==NAME&&(*src=='$'||*src=='%'))token[n++]=*src++;
        token[n]=0;
        if(same(token,"REM")){
            while(*src&&*src!='\n')src++;
            tok=*src?EOL:FINAL;
            if(*src)src++;
        }
    }else{
        src++;
        if(tok=='\n')tok=EOL;
        else if(tok=='<'&&*src=='=')src++,tok=LESS_EQ;
        else if(tok=='>'&&*src=='=')src++,tok=MORE_EQ;
        else if(tok=='<'&&*src=='>')src++,tok=UNEQUAL;
    }
}
static int is(const char *s){return tok==NAME&&same(token,s);}
static int word(const char *s){if(!is(s))return 0;next();return 1;}
static int take(int t){if(tok!=t)return 0;next();return 1;}
static void need(int t){if(!take(t))bad("Missing punctuation");}
static int done(void){return tok==EOL||tok==':'||tok==FINAL||is("ELSE");}
static int emit(int op,int v){
    if(prog.count>=OPS-1){bad("Program too long");return OPS-1;}
    int p=prog.count++;
    prog.code[p]=(Ins){op,0,lineno,v};
    return p;
}
static char names[VARS][IDENT],labels[NAMES][IDENT];
static int nv,nl,target[NAMES],arrays[VARS],na;
static int var(const char *s){
    for(int i=0;i<nv;i++)if(same(names[i],s))return i;
    if(nv>=VARS){bad("Too many variables");return 0;}
    copy(names[nv],s,IDENT);arrays[nv]=-1;
    return nv++;
}
static int textvar(int id){return names[id][0]&&names[id][slen(names[id])-1]=='$';}
static int label(void){
    if(tok!=NAME&&tok!=NUMBER){bad("Expected label");return 0;}
    int i=0;while(i<nl&&!same(labels[i],token))i++;
    if(i==nl){
        if(i>=NAMES){bad("Too many labels");return 0;}
        copy(labels[i],token,IDENT);target[i]=-1;nl++;
    }
    next();return i;
}
static void jump(int op){int id=label();prog.code[emit(op,id)].a=1;}
static void expr(int p);
static void args(int count){need('(');for(int i=0;i<count;i++){if(i)need(',');expr(0);}need(')');}
static void atom(void){
    if(take('-')){expr(8);emit(NEG,0);}
    else if(take('+'))expr(8);
    else if(word("NOT")){expr(4);emit(NOT_,0);}
    else if(take('(')){expr(0);need(')');}
    else if(tok==NUMBER){emit(INTEGER,decimal(token));next();}
    else if(tok==QUOTE){
        int size=slen(token)+1;
        if(pool+size>POOL){bad("Too many string literals");return;}
        emit(STRING,pool);copy(prog.literals+pool,token,size);pool+=size;next();
    }
    else if(word("INKEY$"))emit(KEY,0);
    else if(word("TIMER"))emit(CLOCK,0);
    else if(word("RND")){
        if(tok=='(')args(1);else if(take('*'))expr(8);else emit(INTEGER,32768);
        emit(RANDOM,0);
    }else if(word("SPACE$")){
        args(1);emit(INTEGER,32);emit(FILL,0);
    }else if(tok==NAME){
        static const struct {const char *name;int op,n;} funcs[]={
            {"SQR",SQRT_,1},{"STRING$",FILL,2},{"LEN",LEN_,1},{"STR$",STR_,1},{"VAL",VAL_,1},{"CHR$",CHR_,1},{"ASC",ASC_,1},
            {"ABS",ABS_,1},{"SGN",SGN_,1},{"INT",-1,1},{"LCASE$",LOWER,1},{"UCASE$",UPPER,1},
            {"LEFT$",LEFT_,2},{"RIGHT$",RIGHT_,2},{"MID$",MID_,3},{"POINT",POINT_,2}
        };
        for(unsigned i=0;i<sizeof funcs/sizeof *funcs;i++)if(word(funcs[i].name)){
            args(funcs[i].n);if(funcs[i].op>=0)emit(funcs[i].op,0);return;
        }
        int id=var(token);next();
        if(tok=='('){
            if(arrays[id]<0)bad("Array needs DIM");
            args(1);emit(GET,arrays[id]);
        }else emit(textvar(id)?LOAD_TEXT:LOAD,id);
    }else bad("Expected expression");
}
static int binary(int *prec){
    *prec=4;
    switch(tok){
        case '=':return EQ;case UNEQUAL:return NE;case '<':return LT;case '>':return GT;
        case LESS_EQ:return LE;case MORE_EQ:return GE;
        case '+':*prec=5;return ADD;case '-':*prec=5;return SUB;
        case '^':*prec=9;return POW_;
        case '*':*prec=7;return MUL;case '/':case '\\':*prec=7;return DIV;
    }
    if(is("MOD")){*prec=6;return MOD;}
    if(is("AND")){*prec=3;return AND_;}
    if(is("OR")){*prec=2;return OR_;}
    if(is("XOR")){*prec=1;return XOR_;}
    return -1;
}
static void expr(int p){
    if(depth>=24){bad("Expression too deep");return;}
    depth++;atom();
    while(!*err){
        int level,op=binary(&level);if(op<0||level<p)break;
        next();expr(level+1);emit(op,0);
    }
    depth--;
}

typedef struct {int type,begin,patch,id,limit,step,exits;} Block;
static Block blocks[BLOCKS];
static int nb;
enum { COND, OTHER, WHILE_, DO_, FOR_ };
static Block *openblock(int type){
    if(nb==BLOCKS){bad("Blocks too deep");return &blocks[0];}
    Block *b=&blocks[nb++]; *b=(Block){type,prog.count,-1,0,0,0,-1};return b;
}
static Block *popblock(int type){
    if(!nb||blocks[nb-1].type!=type){bad("Unmatched block");return &blocks[0];}
    return &blocks[--nb];
}
static void patch(int i){if(i>=0)prog.code[i].v=prog.count;}
static void finishloop(Block *b){
    patch(b->patch);
    int i=b->exits;
    while(i>=0&&!*err){
        int nextjump=prog.code[i].v;
        patch(i);i=nextjump;
    }
}
static void exitstmt(void){
    int kind=word("DO")?DO_:word("FOR")?FOR_:-1;
    for(int i=nb-1;i>=0;i--)if(blocks[i].type==kind){
        blocks[i].exits=emit(JMP,blocks[i].exits);return;
    }
    bad("EXIT requires an enclosing loop");
}
static int vartoken(void){
    if(tok!=NAME){bad("Expected variable");return 0;}
    int id=var(token);next();return id;
}
static void stmt(void);
static void inlinebranch(void){
    if(tok==NUMBER){jump(JMP);return;}
    if(done()){bad("Empty branch");return;}
    do {stmt();} while(!*err&&take(':')&&!done());
}
static void ifstmt(void){
    expr(0);if(!word("THEN")){bad("Expected THEN");return;}
    int j=emit(JZ,0);
    if(tok==EOL||tok==FINAL){openblock(COND)->patch=j;return;}
    if(depth>=12){bad("IF too deep");return;}
    depth++;inlinebranch();
    if(word("ELSE")){int end=emit(JMP,0);patch(j);inlinebranch();patch(end);}else patch(j);
    depth--;
}
static void printstmt(void){
    int newline=1;
    while(!done()&&!*err){
        if(tok!=';'&&tok!=','){expr(0);emit(EMIT,0);newline=1;}
        if(take(';'))newline=0;
        else if(take(',')){emit(EMIT,2);newline=0;}
        else break;
    }
    if(newline)emit(EMIT,1);
}
static void forstmt(void){
    int id=vartoken();need('=');expr(0);emit(STORE,id);
    if(!word("TO")){bad("Expected TO");return;}
    Block *b=openblock(FOR_);b->id=id;
    if(nv>VARS-2){bad("Too many variables");return;}
    b->limit=nv++;b->step=nv++;
    names[b->limit][0]=names[b->step][0]=0;
    expr(0);emit(STORE,b->limit);
    if(word("STEP"))expr(0);else emit(INTEGER,1);
    emit(STORE,b->step);
    b->begin=prog.count;
    emit(LOAD,b->step);emit(INTEGER,0);emit(GE,0);
    int neg=emit(JZ,0);
    emit(LOAD,id);emit(LOAD,b->limit);emit(LE,0);
    int end=emit(JMP,0);patch(neg);
    emit(LOAD,id);emit(LOAD,b->limit);emit(GE,0);patch(end);
    b->patch=emit(JZ,0);
}
static void stmt(void){
    if(*err)return;
    if(word("IF"))ifstmt();
    else if(word("ELSE")){
        Block *b=popblock(COND);int j=emit(JMP,0);patch(b->patch);openblock(OTHER)->patch=j;
    }else if(is("ENDIF")||is("END")){
        int end_if=is("ENDIF");next();if(end_if||word("IF")){
            if(!nb||(blocks[nb-1].type!=COND&&blocks[nb-1].type!=OTHER))bad("Unmatched END IF");
            else patch(blocks[--nb].patch);
        }else emit(HALT,0);
    }else if(word("STOP")||word("SYSTEM"))emit(HALT,0);
    else if(word("GOTO"))jump(JMP);
    else if(word("GOSUB"))jump(CALL);
    else if(word("RETURN"))emit(RET,0);
    else if(word("EXIT"))exitstmt();
    else if(word("FOR"))forstmt();
    else if(word("NEXT")){
        Block *b=popblock(FOR_);
        if(tok==NAME&&!is("ELSE")&&vartoken()!=b->id)bad("NEXT variable mismatch");
        emit(LOAD,b->id);emit(LOAD,b->step);emit(ADD,0);emit(STORE,b->id);
        emit(JMP,b->begin);finishloop(b);
    }else if(word("WHILE")){
        Block *b=openblock(WHILE_);expr(0);b->patch=emit(JZ,0);
    }else if(word("WEND")){Block *b=popblock(WHILE_);emit(JMP,b->begin);finishloop(b);}
    else if(word("DO")){
        Block *b=openblock(DO_);
        if(is("WHILE")||is("UNTIL")){int op=is("WHILE")?JZ:JNZ;next();expr(0);b->patch=emit(op,0);}
    }else if(word("LOOP")){
        Block *b=popblock(DO_);
        if(is("WHILE")||is("UNTIL")){int op=is("WHILE")?JNZ:JZ;next();expr(0);emit(op,b->begin);}
        else emit(JMP,b->begin);
        finishloop(b);
    }else if(word("PRINT")||take('?'))printstmt();
    else if(word("INPUT")){
        if(tok==QUOTE){atom();emit(EMIT,0);if(!take(';'))need(',');}
        int id=vartoken();emit(PROMPT,id+textvar(id)*VARS);
    }else if(word("DIM")){
        int id=vartoken();need('(');
        int n=decimal(token);
        if(tok!=NUMBER||n<0||n>=ITEMS||na>=ARRAYS||arrays[id]>=0||textvar(id))bad("Invalid DIM");
        next();need(')');arrays[id]=na++*ITEMS+(n&(ITEMS-1));
    }else if(word("CLS"))emit(CLEAR,0);
    else if(word("SCREEN")){expr(0);emit(PALETTE,0);}
    else if(word("COLOR")){expr(0);if(take(','))expr(0);else emit(INTEGER,-1);emit(COLOR_,0);}
    else if(word("LOCATE")){expr(0);need(',');expr(0);emit(AT,0);}
    else if(word("RANDOMIZE")){expr(0);emit(SEED,0);}
    else if(word("BEEP")){emit(INTEGER,880);emit(INTEGER,2);emit(TONE,0);}
    else if(word("SOUND")){expr(0);need(',');expr(0);emit(TONE,0);}
    else if(is("WAIT")||is("SLEEP")){
        int sec=is("SLEEP");next();if(done())emit(INTEGER,0);else expr(0);emit(DELAY,sec);
    }else if(is("PSET")||is("LINE")||is("CIRCLE")){
        int op=is("PSET")?DOT:is("LINE")?SEGMENT:RING;next();args(2);
        if(op==SEGMENT){need('-');args(2);}
        if(op==RING){need(',');expr(0);}
        if(take(',')&&tok!=',')expr(0);else emit(INTEGER,-1);
        if(op==SEGMENT&&take(',')){if(word("B"))op=BOX;else if(word("BF"))op=SOLID;else bad("Expected B or BF");}
        emit(op,0);
    }else{
        word("LET");int id=vartoken();int array=tok=='(';
        if(array){args(1);if(arrays[id]<0)bad("Array needs DIM");}
        need('=');expr(0);emit(array?PUT:STORE,array?arrays[id]:id);
    }
}
static unsigned compile(const char *source){
    src=source;lineno=1;
    tok=pool=nv=nl=nb=depth=na=errline=0;err[0]=0;
    prog.magic=SIGNATURE;prog.count=0;
    for(int i=0;i<POOL;i++)prog.literals[i]=0;
    next();
    while(tok!=FINAL&&!*err){
        if(take(EOL)||take(':'))continue;
        const char *p=src;while(*p==' '||*p=='\t')p++;
        if(tok==NUMBER||(tok==NAME&&*p==':'&&!is("ELSE")&&!is("CLS")&&!is("PRINT")&&
            !is("RETURN")&&!is("BEEP")&&!is("STOP")&&!is("END")&&!is("SYSTEM")&&!is("DO")&&
            !is("LOOP")&&!is("NEXT")&&!is("WEND")&&!is("SLEEP")&&!is("ENDIF"))){
            int named=tok==NAME,id=label();
            if(target[id]!=-1)bad("Duplicate label");
            target[id]=prog.count;
            if(named)need(':');
            continue;
        }
        stmt();
        if(tok!=FINAL&&tok!=EOL&&tok!=':')bad("Unexpected token");
    }
    if(*err)return 0;
    if(nb)bad("Unclosed block");
    emit(HALT,0);
    for(unsigned i=0;i<prog.count;i++){
        Ins *op=&prog.code[i];
        if(op->a){
            if(target[op->v]<0)fail(op->lineno,"Unknown label");
            op->v=target[op->v];op->a=0;
        }
    }
    return *err?0:HEADER+prog.count*sizeof(Ins);
}

// Validate all externally supplied indices before entry. Runtime checks cover the
// data and call stacks on every path, even for an arbitrary .IBC branch graph.
static int valid(unsigned bytes){
    if(prog.magic!=SIGNATURE||prog.count>OPS||!prog.count||
       bytes!=HEADER+prog.count*sizeof(Ins))return 0;
    for(unsigned i=0;i<prog.count;i++){
        Ins in=prog.code[i];unsigned val=in.v;
        if(in.op>HALT||in.a)return 0;
        switch(in.op){
        case STRING:{
            if(val>=POOL)return 0;
            unsigned n=0;
            while(val+n<POOL&&prog.literals[val+n])n++;
            if(n>=TEXT||val+n>=POOL)return 0;
            break;
        }
        case JMP:case JZ:case JNZ:case CALL:if(val>=prog.count)return 0;break;
        case LOAD:case LOAD_TEXT:case STORE:if(val>=VARS)return 0;break;
        case GET:case PUT:if(val>=ARRAYS*ITEMS)return 0;break;
        case PROMPT:if(val>=VARS*2)return 0;break;
        case EMIT:if(val>2)return 0;break;
        case DELAY:if(val>1)return 0;break;
        }
    }
    return 1;
}

enum {WIDTH=320,HEIGHT=200,COLS=40,ROWS=18};
typedef struct { int n,str;char s[TEXT]; } Value;
typedef struct { u8 ch,fg,bg; } Cell;
static struct {
    Value stack[STACK],var[VARS];
    int array[ARRAYS*ITEMS],calls[STACK],sp,rp;
    unsigned pc,seed,wake;
    int col,row,fg,bg,active,prompt,waitkey,paused;
    char keys[32],input[TEXT];
    u8 pixels[HEIGHT][WIDTH];
    Cell console[ROWS][COLS];
} vm;
static void putc_b(char c){
    if(c!='\n')vm.console[vm.row][vm.col++]=(Cell){(u8)c,vm.fg,vm.bg};
    if(c=='\n'||vm.col==COLS){vm.row++;vm.col=0;}
    if(vm.row>=ROWS){
        memmove(vm.console,vm.console+1,sizeof(vm.console[0])*(ROWS-1));
        memset(vm.console[--vm.row],0,sizeof(vm.console[0]));
    }
}
static void say(const char *s){while(*s)putc_b(*s++);}
static void clear_output(void){
    vm.col=vm.row=0;
    memset(vm.console,0,sizeof vm.console);
    memset(vm.pixels,vm.bg,sizeof vm.pixels);
}
static int bound(int x,int lo,int hi){return x<lo?lo:x>hi?hi:x;}
static int magnitude(int x){return x<0?(int)(0u-(unsigned)x):x;}
static void plot(int x,int y,int color){
    if((unsigned)x<WIDTH&&(unsigned)y<HEIGHT)vm.pixels[y][x]=color;
}
static void shape(int op,int x,int y,int r,int b,int color){
    if(color<0)color=vm.fg;
    // Limit the work per drawing instruction even with hostile coordinates.
    x=bound(x,-512,832);y=bound(y,-512,712);
    r=bound(r,-512,832);b=bound(b,-512,712);
    if(op==DOT)plot(x,y,color);
    if(op==RING){
        int k=0,t=1-r;
        while(k<=r){
            for(int a=-1;a<=1;a+=2)for(int q=-1;q<=1;q+=2){
                plot(x+a*r,y+q*k,color);plot(x+a*k,y+q*r,color);
            }
            k++;if(t>=0)t-=2*--r;
            t+=2*k+1;
        }
    }
    if(op==SEGMENT){
        int dx=magnitude(r-x),dy=-magnitude(b-y),sx=x<r?1:-1,sy=y<b?1:-1,d=dx+dy;
        for(;;){
            plot(x,y,color);if(x==r&&y==b)break;
            int twice=d*2;
            if(twice>=dy)d+=dy,x+=sx;
            if(twice<=dx)d+=dx,y+=sy;
        }
    }
    if(op==BOX||op==SOLID){
        if(x>r){int t=x;x=r;r=t;}
        if(y>b){int t=y;y=b;b=t;}
        int left=bound(x,0,WIDTH),right=bound(r+1,0,WIDTH);
        for(int i=bound(y,0,HEIGHT);i<=b&&i<HEIGHT;i++){
            if(op==SOLID||i==y||i==b)memset(&vm.pixels[i][left],color,right-left);
            else {plot(x,i,color);plot(r,i,color);}
        }
    }
}
static void number(Value *v,int n){v->n=n;v->str=0;}
static void string(Value *v,const char *s){v->str=1;copy(v->s,s,TEXT);v->n=decimal(v->s);}
static const char *astext(Value *v){if(!v->str)digits(v->s,v->n);return v->s;}
static void binaryop(int op,Value *a,Value *b){
    int x=a->n,y=b->n;
    if((a->str||b->str)&&(op==ADD||(op>=EQ&&op<=GE))){
        astext(a);astext(b);
        if(op==ADD){
            int n=slen(a->s);
            if(n+slen(b->s)>=TEXT){bad("String too long");return;}
            copy(a->s+n,b->s,TEXT-n);a->str=1;a->n=decimal(a->s);return;
        }
        x=strcmp(a->s,b->s);y=0;
    }
    switch(op){
    case ADD:number(a,(unsigned)x+y);break;
    case SUB:number(a,(unsigned)x-y);break;
    case MUL:number(a,(unsigned)x*y);break;
    case DIV:case MOD:
        if(y==0)bad("Division by zero");
        else if(y==-1)number(a,op==DIV?0u-(unsigned)x:0);
        else number(a,op==DIV?x/y:x%y);
        break;
    case EQ:number(a,-(x==y));break;
    case NE:number(a,-(x!=y));break;
    case LT:number(a,-(x<y));break;
    case LE:number(a,-(x<=y));break;
    case GT:number(a,-(x>y));break;
    case GE:number(a,-(x>=y));break;
    case AND_:number(a,x&y);break;
    case OR_:number(a,x|y);break;
    case XOR_:number(a,x^y);break;
    case POINT_:number(a,(unsigned)x<WIDTH&&(unsigned)y<HEIGHT?vm.pixels[y][x]:-1);break;
    case RIGHT_:case LEFT_:{
        int n=slen(astext(a));y=bound(y,0,n);
        if(op==RIGHT_)memmove(a->s,a->s+n-y,y);
        a->s[y]=0;a->n=decimal(a->s);a->str=1;break;
    }
    }
}
static char popkey(void){
    char c=vm.keys[0];
    if(c)memmove(vm.keys,vm.keys+1,sizeof(vm.keys)-1);
    return c;
}
static void vmkey(int key){
    if(key>255||key<=0)return;
    if(vm.prompt>=0){
        int n=slen(vm.input);
        if(key==13||key==10){
            say(vm.input);putc_b('\n');
            if(vm.prompt>=VARS)string(&vm.var[vm.prompt-VARS],vm.input);
            else number(&vm.var[vm.prompt],decimal(vm.input));
            vm.input[0]=0;vm.prompt=-1;
        }else if(key==8){if(n)vm.input[n-1]=0;}
        else if(key>=32&&n<TEXT-1)vm.input[n]=key,vm.input[n+1]=0;
    }else if(vm.waitkey)vm.waitkey=0;
    else {int n=slen(vm.keys);if(n<31)vm.keys[n]=key;}
}
static void startvm(void){
    memset(&vm,0,sizeof vm);
    vm.active=1;vm.prompt=-1;vm.fg=15;vm.seed=1;vm.wake=ticks;
}
static void execute(int single){
    if(!vm.active||vm.prompt>=0||vm.waitkey||(int)(ticks-vm.wake)<0)return;
    int fuel=3000;
    unsigned first=vm.pc;
    while(fuel>0&&vm.active&&!*err){
        if(vm.pc>=prog.count){bad("No END instruction");break;}
        if(single&&fuel<3000&&prog.code[first].lineno!=prog.code[vm.pc].lineno)break;
        Ins i=prog.code[vm.pc++];int op=i.op,v=i.v;
        lineno=i.lineno;fuel--;
        int n=0,push=0;
        if(op==INTEGER||op==STRING||op==LOAD||op==LOAD_TEXT||op==CLOCK||op==KEY)push=1;
        else if((op>=ADD&&op<=RIGHT_)||op==POW_||op==FILL)n=2,push=1;
        else if((op>=NEG&&op<=LOWER)||op==RANDOM||op==GET||op==SQRT_)n=1,push=1;
        else if(op==MID_)n=3,push=1;
        else if(op==POINT_)n=2,push=1;
        else if(op==SEGMENT||op==BOX||op==SOLID)n=5;
        else if(op==RING)n=4;
        else if(op==DOT)n=3;
        else if(op==PUT||op==COLOR_||op==AT||op==TONE)n=2;
        else if(op==STORE||op==SEED||op==DELAY||op==PALETTE||op==JZ||op==JNZ||(op==EMIT&&!v))n=1;
        if(vm.sp<n||vm.sp-n+push>STACK){bad("Value stack fault");break;}
        vm.sp-=n;Value *a=vm.stack+vm.sp;vm.sp+=push;
        int x=n?a->n:0,y=n>=2?a[1].n:0,z=n>=3?a[2].n:0;
        switch(op){
        case INTEGER:number(a,v);break;
        case STRING:string(a,prog.literals+v);break;
        case LOAD:*a=vm.var[v];break;
        case LOAD_TEXT:*a=vm.var[v];if(!a->str&&!a->n)string(a,"");break;
        case SQRT_:{
            if(x<0){bad("Square root of negative value");break;}
            unsigned root=0;
            for(unsigned b=32768;b;b>>=1)if((root+b)*(root+b)<=(unsigned)x)root+=b;
            number(a,root);break;
        }
        case POW_:{
            if(y<0){bad("Negative exponent");break;}
            unsigned pow=1,base=x;
            while(y){if(y&1)pow*=base;y>>=1;base*=base;}
            number(a,pow);break;
        }
        case FILL:
            if(x<0||x>=TEXT)bad("String too long");
            else {
                memset(a->s,a[1].str?a[1].s[0]:y,x);a->s[x]=0;
                a->str=1;a->n=decimal(a->s);
            }
            break;
        case STORE:vm.var[v]=*a;break;
        case GET:case PUT:
            if((unsigned)x>(unsigned)(v%ITEMS))bad("Array index out of bounds");
            else if(op==GET)number(a,vm.array[v/ITEMS*ITEMS+x]);
            else vm.array[v/ITEMS*ITEMS+x]=y;
            break;
        case RANDOM:
            vm.seed=vm.seed*1664525u+1013904223u;
            number(a,x>0?(vm.seed>>1)%(unsigned)x:0);break;
        case SEED:vm.seed=x;break;
        case CLOCK:number(a,ticks/100);break;
        case KEY:string(a,(char[2]){popkey(),0});break;
        case NEG:number(a,0u-(unsigned)x);break;
        case NOT_:number(a,~x);break;
        case ABS_:number(a,magnitude(x));break;
        case LEN_:number(a,slen(astext(a)));break;
        case SGN_:number(a,(x>0)-(x<0));break;
        case STR_:digits(a->s,x);a->str=1;break;
        case CHR_:string(a,(char[2]){x,0});break;
        case ASC_:number(a,(u8)*astext(a));break;
        case VAL_:number(a,x);break;
        case UPPER:case LOWER:
            astext(a);a->str=1;
            for(char *p=a->s;*p;p++)*p=op==UPPER?upper(*p):(*p>='A'&&*p<='Z'?*p+32:*p);
            break;
        case MID_:{
            int len=slen(astext(a));y=bound(y,1,len+1)-1;z=bound(z,0,len-y);
            memmove(a->s,a->s+y,z);a->s[z]=0;a->n=decimal(a->s);a->str=1;break;
        }
        case EMIT:
            if(v==2){do{putc_b(' ');}while(vm.col%8);}
            else if(v)putc_b('\n');else say(astext(a));
            break;
        case PROMPT:vm.prompt=v;say("? ");return;
        case AT:vm.row=bound(x,1,ROWS)-1;vm.col=bound(y,1,COLS)-1;break;
        case COLOR_:vm.fg=x&255;if(y>=0)vm.bg=y&255;break;
        case PALETTE:case CLEAR:clear_output();fuel-=400;break;
        case DOT:shape(op,x,y,0,0,z);break;
        case RING:shape(op,x,y,z,0,a[3].n);fuel-=80;break;
        case SEGMENT:case BOX:case SOLID:
            shape(op,x,y,z,a[3].n,a[4].n);fuel-=op==SOLID?400:64;break;
        case TONE:
            y=bound(y,1,100)*55;beep(bound(x,37,20000),y);
            vm.wake=ticks+(y+9)/10;return;
        case DELAY:
            if(x<=0){vm.waitkey=!popkey();}
            else vm.wake=ticks+(v?bound(x,1,86400)*100:(bound(x,1,86400000)+9)/10);
            return;
        case JZ:case JNZ:if((x!=0)==(op==JNZ))vm.pc=v;break;
        case JMP:vm.pc=v;break;
        case CALL:if(vm.rp>=STACK)bad("Call stack full");else {vm.calls[vm.rp++]=vm.pc;vm.pc=v;}break;
        case RET:if(!vm.rp)bad("RETURN without GOSUB");else vm.pc=vm.calls[--vm.rp];break;
        case HALT:vm.active=0;break;
        default:binaryop(op,a,a+1);break;
        }
    }
    if(*err)vm.active=0;
}

static void step(void){execute(0);}

// Samples are ordinary editable source. Their output uses the same compiler
// and loader as an application built from a blank document.
static const char rain[]=
"' RAIN  /  Move the bucket with A and D\n"
"' Catch twelve drops. Q quits. F5 runs.\n"
"SCREEN 13\n"
"RANDOMIZE TIMER\n"
"X = 150: S = 0: LIFE = 3\n"
"DO\n"
"  R = 20 + RND(280)\n"
"  FOR Y = 8 TO 178 STEP 5\n"
"    K$ = UCASE$(INKEY$)\n"
"    IF K$ = \"Q\" THEN END\n"
"    IF K$ = \"A\" AND X > 20 THEN X = X - 14\n"
"    IF K$ = \"D\" AND X < 300 THEN X = X + 14\n"
"    CLS\n"
"    COLOR 11\n"
"    PRINT \"  RAIN    Caught \"; S; \"   Lives \"; LIFE\n"
"    LINE (0,0)-(319,199),1,BF\n"
"    LINE (0,192)-(319,199),3,BF\n"
"    LINE (X-18,180)-(X+18,190),14,BF\n"
"    LINE (X-14,180)-(X+14,186),1,BF\n"
"    CIRCLE (R,Y),4,11\n"
"    LINE (R,Y-6)-(R,Y+2),15\n"
"    LOCATE 17,4: PRINT \"[A] Left     [D] Right     [Q] Quit\"\n"
"    WAIT 55 - S * 2\n"
"  NEXT Y\n"
"  IF ABS(R - X) <= 18 THEN\n"
"    S = S + 1\n"
"    SOUND 660 + S * 20, 1\n"
"  ELSE\n"
"    LIFE = LIFE - 1\n"
"    SOUND 130, 3\n"
"  END IF\n"
"LOOP UNTIL LIFE = 0 OR S = 12\n"
"CLS\n"
"IF S = 12 THEN PRINT \"Clear skies!\" ELSE PRINT \"Storm over!\"\n"
"PRINT \"Caught \"; S; \" drops.\"\n";
static const char guess[]=
"RANDOMIZE TIMER\n"
"N = 1 + RND(100)\n"
"PRINT \"Guess my number from 1 to 100.\"\n"
"DO\n"
"  INPUT \"Your guess\"; A\n"
"  T = T + 1\n"
"  IF A > N THEN PRINT \"Lower!\"\n"
"  IF A < N THEN PRINT \"Higher!\"\n"
"LOOP UNTIL A = N\n"
"BEEP: PRINT \"You got it in \"; T; \" tries.\"\n";
static int save_data(int parent,const char *name,const void *data,int n,int overwrite){
    int id=fs_find(parent,name);
    if(id<0)id=fs_create(parent,name,0);
    else if(!overwrite||files[id].dir)return -1;
    if(id<0||!fs_write(id,data,n))return -1;
    return id;
}
void basic_init(void){
    save_data(DOCS,"Rain.bas",rain,slen(rain),0);
    save_data(DOCS,"Guess.bas",guess,slen(guess),0);
    static const char orbit[]="SCREEN 13\nT=0\nDO\nX=RND(320)\nY=RND(200)\n"
        "CIRCLE (X,Y), 4+RND(40), 16+RND(240)\nT=T+1\nIF T MOD 250 = 0 THEN CLS\nWAIT 50\nLOOP\n";
    unsigned osz=compile(orbit);
    if(osz&&valid(osz)){
        save_data(DOCS,"Orbit.bas",orbit,slen(orbit),0);
        save_data(APPS,"Orbit.ibc",&prog,osz,0);
    }
    unsigned sz=compile(rain);
    if(sz&&valid(sz))save_data(APPS,"Rain.ibc",&prog,sz,0);
    else trace("BASIC sample compilation failed");
}
enum { EDIT, OUTPUT, HELP, SAVE_AS };
static struct {
    int mode,len,pos,left,top,modified,confirm,external,ready;
    char buf[MAX_DATA+1],name[MAX_NAME],msg[96],newname[MAX_NAME];
    int folder;
} ed;
static int bol(int p){while(p&&ed.buf[p-1]!='\n')p--;return p;}
static int eol(int p){while(p<ed.len&&ed.buf[p]!='\n')p++;return p;}
static int rowof(int p){
    int n=0;while(p)if(ed.buf[--p]=='\n')n++;
    return n;
}
static int atrow(int r){
    int p=0;
    while(r-->0&&p<ed.len){p=eol(p);if(p<ed.len)p++;}
    return p;
}
static int nrows(int h){return bound((h-54)/16,1,200);}
static int ncols(int w){return bound((w-64)/8,1,400);}
static void follow(int w,int h){
    int col=ed.pos-bol(ed.pos),row=rowof(ed.pos);
    ed.top=bound(ed.top,row-nrows(h)+1,row);
    ed.left=bound(ed.left,col-ncols(w)+1,col);
}
static void note(const char *s){copy(ed.msg,s,sizeof ed.msg);}
static void report(void){
    fmt(ed.msg,sizeof ed.msg,"Line %d / %s",errline,err);
    trace(ed.msg);
    if(ed.mode==OUTPUT){
        char frame[64];
        fmt(frame,sizeof frame,"BASIC next instruction %u, stack depth %d",vm.pc,vm.sp);
        trace(frame);
        for(int i=vm.rp-1;i>=0;i--){
            int at=vm.calls[i]-1;
            fmt(frame,sizeof frame,"BASIC call at %d, source line %d",at,(int)prog.code[at].lineno);
            trace(frame);
        }
    }
}
static int ends(const char *s,const char *ext){
    int i=slen(s)-slen(ext);return i>=0&&ieq(s+i,ext);
}
static void openbasic(int f){
    if(f>=MAX_FILES||(f>=0&&(!files[f].used||files[f].dir))){note("File unavailable");return;}
    if(f>=0&&ends(files[f].name,".ibc")){
        int size=files[f].size;
        vm.active=0;ed.mode=EDIT;*err=0;
        if(size<(int)HEADER||(unsigned)size>sizeof prog){note("Invalid app size");return;}
        memcpy(&prog,fs_data(f),size);
        if(!valid(size)){note("Invalid app code");return;}
        ed.external=1;ed.mode=OUTPUT;startvm();note(files[f].name);return;
    }
    if(ed.modified){vm.active=0;ed.mode=EDIT;note("Save edits before opening another source file");return;}
    memset(&ed,0,sizeof ed);vm.active=0;ed.ready=1;
    ed.folder=f<0?DOCS:files[f].parent;
    copy(ed.name,f<0?"Untitled.bas":files[f].name,MAX_NAME);
    if(f>=0){
        const u8 *s=fs_data(f);
        for(int i=0;i<files[f].size&&i<MAX_DATA&&s[i];i++)
            if(s[i]!='\r')ed.buf[ed.len++]=s[i]=='\t'?' ':s[i];
    }
    note("F5 runs   F6 builds to Apps   F1 help");
}
static void build(int runnow,int w,int h){
    unsigned size=compile(ed.buf);
    if(!size||!valid(size)){
        if(!*err)fail(1,"Invalid output");
        report();ed.pos=atrow(errline-1);follow(w,h);return;
    }
    if(runnow){
        ed.mode=OUTPUT;ed.external=0;startvm();note("Running");
    }else{
        char name[MAX_NAME];copy(name,ed.name,sizeof name);
        int n=slen(name);if(ends(name,".bas"))n-=4;
        n=bound(n,0,MAX_NAME-5);copy(name+n,".ibc",5);
        if(save_data(APPS,name,&prog,size,1)<0)note("Build failed / Apps may be full");
        else fmt(ed.msg,sizeof ed.msg,"Built Apps/%s",name);
    }
}
static void save(int rename){
    if(rename){
        if(!*ed.newname){note("Enter a filename");return;}
        int n=slen(ed.newname);
        if(!ends(ed.newname,".bas"))copy(ed.newname+n,".bas",MAX_NAME-n);
    }
    int folder=rename?DOCS:ed.folder;
    const char *name=rename?ed.newname:ed.name;
    if(save_data(folder,name,ed.buf,ed.len,!rename)<0){
        note("Save failed / check name or use Save as");return;
    }
    if(rename)copy(ed.name,name,MAX_NAME);
    ed.folder=folder;ed.mode=EDIT;ed.modified=0;
    fmt(ed.msg,sizeof ed.msg,"Saved %s",ed.name);
}
static void editkey(int k,int mods,int w,int h){
    if((mods&CTRL)&&k=='s')k=K_F2;
    if(k==K_F1){ed.mode=HELP;return;}
    if(k==K_F2&&(mods&SHIFT)){
        ed.mode=SAVE_AS;ed.newname[0]=0;note("Save a new .bas file in Documents / Enter accepts");return;
    }
    if(k==K_F2){save(0);return;}
    if(k==K_F5||k==K_F6||k==K_F8){
        build(k!=K_F6,w,h);
        if(k==K_F8&&ed.mode==OUTPUT)vm.paused=1;
        return;
    }
    if((mods&CTRL)&&k=='n'){
        if(ed.modified&&!ed.confirm){ed.confirm=1;note("New again discards unsaved work");return;}
        ed.modified=0;openbasic(-1);return;
    }
    ed.confirm=0;*ed.msg=0;
    int p=ed.pos;
    if(k==K_LEFT&&p>0)p--;
    else if(k==K_RIGHT&&p<ed.len)p++;
    else if(k==K_HOME)p=mods&CTRL?0:bol(p);
    else if(k==K_END)p=mods&CTRL?ed.len:eol(p);
    else if(k==K_UP||k==K_DOWN||k==K_PGUP||k==K_PGDN){
        int n=k==K_UP?-1:k==K_DOWN?1:k==K_PGUP?-nrows(h):nrows(h);
        int q=atrow(rowof(p)+n);p=bound(q+p-bol(p),q,eol(q));
    }else if((k==8&&p>0)||(k==K_DEL&&p<ed.len)){
        if(k==8)p--;
        memmove(ed.buf+p,ed.buf+p+1,ed.len-p);ed.len--;ed.modified=1;
    }else if((k>=32&&k<=255)||k==13||k==10||k==9){
        int n=k==9?2:1;
        if(ed.len+n>MAX_DATA){note("Document full");return;}
        memmove(ed.buf+p+n,ed.buf+p,ed.len-p+1);
        memset(ed.buf+p,k==9?' ':k==13?'\n':k,n);ed.len+=n;p+=n;ed.modified=1;
    }
    ed.pos=p;follow(w,h);
}
static u32 colorof(int n){
    static const u32 rgb[16]={BLACK,0x0000aa,0x00aa00,0x00aaaa,0xaa0000,0xaa00aa,0xaa5500,0xaaaaaa,
        0x555555,0x5555ff,0x55ff55,0x55ffff,0xff5555,0xff55ff,0xffff55,WHITE};
    if(n<16)return rgb[n];
    return ((n>>5)*36<<16)|(((n>>2)&7)*36<<8)|(n&3)*85;
}
static void drawoutput(int w,int h){
    rect(0,0,w,h,BLACK);
    int x=(w-WIDTH)/2,y=(h-22-HEIGHT)/2;
    for(int r=0;r<HEIGHT;r++){
        for(int c=0;c<WIDTH;){
            int end=c+1;u8 color=vm.pixels[r][c];
            while(end<WIDTH&&vm.pixels[r][end]==color)end++;
            if(color)rect(x+c,y+r,end-c,1,colorof(color));
            c=end;
        }
    }
    y=(h-22-ROWS*16)/2;
    for(int r=0;r<ROWS;r++)for(int c=0;c<COLS;c++){
        Cell cell=vm.console[r][c];
        if(!cell.ch)continue;
        int px=x+c*8,py=y+r*16;
        rect(px,py,8,16,colorof(cell.bg));glyph(px,py,cell.ch,colorof(cell.fg));
    }
    if(vm.prompt>=0){
        int len=slen(vm.input),n=COLS-vm.col-1;
        text(x+vm.col*8,y+vm.row*16,vm.input+(len>n?len-n:0),WHITE);
        glyph(x+bound(vm.col+len,0,COLS-1)*8,y+vm.row*16,'_',WHITE);
    }
    rect(0,h-22,w,22,FACE);
    char state[52];
    int nextline=vm.pc<prog.count?prog.code[vm.pc].lineno:0;
    if(vm.paused)fmt(state,sizeof state,"Line %d / F8 Step / F5 Continue",nextline);
    text(7,h-19,*err?ed.msg:!vm.active?"Finished":vm.prompt>=0?"Type a value, then Enter":
        vm.waitkey?"Press a key":vm.paused?state:ed.msg,NAVY);
    button(w-104,h-22,104,22,"Esc Editor",0);
}
static const char *const help[]={
    "INFINITY BASIC    /    F1 or Esc returns to source",
    "F2 Save  Shift+F2 Save as  Ctrl+N New  F5 Run",
    "F6 Build writes Apps/<name>.ibc. Open it to play.",
    "Esc interrupts any program. Files opens .bas source.",
    "F8 pauses or steps by line. F5 resumes.",
    "Integers, strings ($), DIM A(99), INPUT, PRINT",
    "IF ... THEN ... ELSE ... / END IF, FOR ... NEXT",
    "DO ... LOOP UNTIL ..., WHILE ... WEND, GOSUB, RETURN",
    "SCREEN 13   /   320 x 200, 256 colors, text overlay",
    "PSET (X,Y),C    LINE (X,Y)-(X2,Y2),C,BF    CLS",
    "CIRCLE (X,Y),R,C    COLOR F,B    LOCATE ROW,COL",
    "INKEY$ reads a key. RND(N) returns 0 through N-1.",
    "WAIT 50 pauses 50 ms. SOUND 440,9 plays half a sec.",
    "Try Rain.bas or Guess.bas in the documents folder."
};
static const char *const actions[]={"New","Save F2","Save as","Run F5","Build F6","Help"};
static void draweditor(int w,int h){
    for(int i=0;i<6;i++)button(2+i*80,2,79,23,actions[i],ed.mode==HELP&&i==5);
    rect(1,27,w-2,h-51,NAVY);
    if(ed.mode==HELP){
        for(unsigned i=0;i<sizeof help/sizeof *help;i++)text(10,34+i*17,help[i],i?WHITE:0xffff55);
    }else if(ed.mode==SAVE_AS){
        text(18,50,"New source filename",WHITE);
        rect(18,75,312,22,WHITE);text(21,78,ed.newname,BLACK);
        glyph(21+slen(ed.newname)*8,78,'_',BLACK);
        button(18,110,90,23,"Save",0);button(116,110,90,23,"Cancel",0);
    }else{
        int p=atrow(ed.top),rows=nrows(h);
        rect(1,27,44,h-51,0x000060);
        for(int r=0;r<rows&&p<=ed.len;r++){
            int end=eol(p),y=29+r*16,comment=0,quoted=0;
            char num[12];digits(num,ed.top+r+1);text(42-slen(num)*8,y,num,0x71ccdb);
            if(p<=ed.pos&&ed.pos<=end)rect(45,y,w-62,16,0x1630a0);
            for(int q=p;q<=end&&q-p<ed.left+ncols(w);q++){
                int x=48+(q-p-ed.left)*8;char ch=q==end?' ':ed.buf[q];
                if(!quoted&&ch=='\'')comment=1;
                u32 ink=comment?0x60efca:quoted||ch=='"'?0xffff77:digit(ch)?0x83e7ff:WHITE;
                if(ch=='"')quoted=!quoted;
                if(q-p<ed.left)continue;
                if(q==ed.pos){rect(x,y,8,16,0xffee66);ink=NAVY;}
                glyph(x,y,ch,ink);
            }
            p=end+1;
        }
        int total=rowof(ed.len)+1,track=h-84;
        rect(w-16,27,15,h-51,FACE);
        button(w-16,27,15,16,"^",0);button(w-16,h-40,15,16,"v",0);
        int size=bound(track*rows/total,8,track);
        bevel(w-16,43+ed.top*(track-size)/total,15,size,0);
    }
    char info[128];fmt(info,sizeof info,"%s%s   %d:%d   %s",ed.modified?"*":"",ed.name,rowof(ed.pos)+1,ed.pos-bol(ed.pos)+1,ed.msg);
    bevel(1,h-23,w-2,22,1);text(6,h-20,slen(info)*8>w-12&&*ed.msg?ed.msg:info,NAVY);
}
void basic_event(EVENT_ARGS){
    (void)id;(void)c;
    if(ev==EV_OPEN){
        if(!ed.ready)openbasic(fs_find(DOCS,"Rain.bas"));
        if(a>=0)openbasic(a);
    }else if(ev==EV_CLOSE){
        vm.active=0;ed.mode=EDIT;
    }else if(ev==EV_DRAW){
        if(ed.mode==OUTPUT)drawoutput(w,h);else draweditor(w,h);
    }else if(ed.mode==OUTPUT){
        if(ev==EV_KEY&&a==K_F8&&vm.active){
            if(vm.paused){execute(1);if(*err)report();}
            vm.paused=1;
        }else if(ev==EV_KEY&&a==K_F5&&vm.active)vm.paused=0;
        else if(ev==EV_TICK&&vm.active&&!vm.paused){
            if(vm.prompt>=0||vm.waitkey||(int)(ticks-vm.wake)<0)return;
            step();if(*err)report();dirty();
        }else if((ev==EV_KEY&&a==27)||(ev==EV_DOWN&&a>=w-104&&b>=h-22)){
            vm.active=0;ed.mode=EDIT;
            if(!ed.external&&*err){ed.pos=atrow(errline-1);follow(w,h);}
            else note("Ready");
        }else if(ev==EV_KEY&&vm.active)vmkey(a);
    }else if(ed.mode==SAVE_AS){
        if(ev==EV_DOWN&&b>=110&&b<133&&a>=18&&a<206){ev=EV_KEY;a=a<110?13:27;}
        if(ev==EV_KEY){
            int n=slen(ed.newname);
            if(a==27){ed.mode=EDIT;note("Cancelled");}
            else if(a==13||a==10)save(1);
            else if(a==8&&n)ed.newname[n-1]=0;
            else if(a>=32&&a<=126&&n<MAX_NAME-5)ed.newname[n]=a,ed.newname[n+1]=0;
        }
    }else if(ed.mode==HELP){
        if(ev==EV_DOWN||(ev==EV_KEY&&(a==27||a==K_F1)))ed.mode=EDIT;
    }else if(ev==EV_KEY)editkey(a,b,w,h);
    else if(ev==EV_WHEEL)ed.top=bound(ed.top+a,0,rowof(ed.len));
    else if(ev==EV_DOWN){
        if(b<26&&a>=2&&a<482){
            int i=(a-2)/80;
            static const int keys[]={'n',K_F2,K_F2,K_F5,K_F6,K_F1};
            editkey(keys[i],i==0?CTRL:i==2?SHIFT:0,w,h);
        }else if(b>=27&&b<h-24){
            if(a>=w-16&&h>83){
                int end=rowof(ed.len);
                ed.top=bound(b<43?ed.top-1:b>=h-40?ed.top+1:(b-43)*end/(h-83),0,end);
            }else{
                int p=atrow(ed.top+(b-27)/16);ed.pos=bound(p+ed.left+(a-45)/8,p,eol(p));
                follow(w,h);
            }
        }
    }
}
