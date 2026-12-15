/* Pure parser tests. No port access or platform emulation. */
#include "../src/devices.c"
#include "../src/font.c"
volatile u32 ticks;
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
static Dword rnd=53;
static Byte random_byte(void) {
    rnd=rnd*1664525u+1013904223u;
    return rnd>>24;
}
int main(void) {
    u8 font[256][16];
    fallback_font(font);
    for(int c=1;c<255;c++) {
        if(c==32) continue;
        for(int i=0;i<c;i++) CHECK(memcmp(font[c],font[i],16)!=0);
    }
    for(int y=0;y<16;y++) {
        CHECK(font[179][y]==24 && font[186][y]==36);
        CHECK(font[196][y]==((y==7 || y==8)?255:0));
        CHECK(font[205][y]==((y==6 || y==9)?255:0));
        CHECK(font[219][y]==255 && font[255][y]==0);
        CHECK(font[219][y]==(font[220][y]|font[223][y]));
        CHECK(font[219][y]==(font[221][y]|font[222][y]));
    }
    static const Byte system_table[]={
        1,7,0,0,1,2,3,'A',0,'B','C',0,'D',0,0,
        0,9,0,0,1,2,0,0,3,'V',0,'1',0,'9','5',0,0,
        4,24,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,0,100,0,'X',0,0,
        17,17,0,0,0,0,0,0,0,0,0,0,0,4,0,0,1,'D','0',0,0,
        127,4,0,0,0,0
    };
    CHECK(address_ok(0x500,1));
    CHECK(!address_ok(0xfffff800,4096));
    CHECK(!address_ok(0xb0000,4096));
    CHECK(!address_ok(0x9ffff,2));
    CHECK(!address_ok(0xf0000,0));
    CHECK(!address_ok(0x100000,0x100001));
    CHECK(checksum((Byte[]){0xff,1},2));
    CHECK(!checksum((Byte[]){0xfe,1},2));
    CHECK(dmi_walk(system_table,sizeof(system_table),4096)==5);
    CHECK(!strcmp(rows[0],"System A BC D"));
    CHECK(!strcmp(rows[1],"Firmware V 1 95"));
    CHECK(!strcmp(rows[2],"CPU X  100 MHz"));
    CHECK(!strcmp(rows[3],"Memory D0  1024 MB"));
    CHECK(dmi_walk(system_table,sizeof(system_table),1)==1);
    CHECK(!dmi_walk(system_table,14,4096));
    CHECK(!dmi_walk((Byte[]){0,1,0,0,0,0},6,1));
    CHECK(!dmi_walk((Byte[]){0,4,1,0,1,0},6,1));
    CHECK(!dmi_walk((Byte[]){0,255,1,0,0,0},6,1));
    const Byte s5[]={8,92,'_','S','5','_',0x12,8,4,10,5,10,6,0,0};
    CHECK(aml_s5(s5,sizeof(s5)));
    CHECK(s5a==5 && s5b==6);
    for(unsigned n=0;n<sizeof(s5);n++) CHECK(!aml_s5(s5,n));
    CHECK(aml_s5((Byte[]){8,'_','S','5','_',0x12,4,2,0,1},10));
    CHECK(s5a==0 && s5b==1);
    CHECK(!aml_s5((Byte[]){8,'_','S','5','_',0x12,5,2,10,8,1},11));
    CHECK(!aml_s5((Byte[]){8,'_','S','5','_',0x12,5,2,11,1,1},11));
    CHECK(aml_s5((Byte[]){8,'_','S','5','_',0x12,0x47,0,2,11,5,0,1},13));
    CHECK(s5a==5 && s5b==1);
    ticks=0xfffffffe;
    Dword target=deadline_ms(37);
    CHECK(!expired(target));
    ticks=1;
    CHECK(!expired(target));
    ticks=2;
    CHECK(expired(target));
    /* Exercise malformed variable length fields and record truncation. */
    for(int trial=0;trial<24000;trial++) {
        int n=random_byte()+12;
        Byte bytes[n];
        for(int k=0;k<n;k++) bytes[k]=random_byte();
        for(int i=0;i<7;i++) bytes[i]=s5[i];
        bytes[7]=random_byte()&63;
        (void)aml_s5(bytes,n);
        row_count=0;
        bytes[0]=(Byte[]){0,1,2,4,17}[trial%5];
        bytes[1]=random_byte()%36;
        if(trial&1) bytes[n-2]=bytes[n-1]=0;
        (void)dmi_walk(bytes,n,4096);
        CHECK(row_count<NROWS);
        for(int k=0;k<row_count;k++) CHECK(strlen(rows[k])<NCOLS);
    }
    return 0;
}
