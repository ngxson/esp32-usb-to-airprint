#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "et_scan.h"

enum {JPEG,RGB,NAK,REJECT,CANCEL,SHORT,BAD,FAILWRITE,BUSY,TIMEOUT};
static int mode,finished,stopped;
static volatile bool cancel;
static char cmd[13],params[256];
static unsigned char queue[65536],jpeg[65536],out[65536],rgb[64*(64*3+3)];
static size_t begin,end,size,jlen;
static int store(void *dst,const uint8_t *data,size_t n){
    if(mode==FAILWRITE)return -1;
    assert(size+n<=sizeof out);
    memcpy(out+size,data,n);size+=n;return 0;
}
static int write_cmd(void *ctx,const uint8_t *b,size_t n,int ms){
    assert(begin==end);begin=end=0;
    if(n==2){
        assert(!memcmp(b,"\x1cX",2));queue[end++]=mode==NAK?21:6;return n;
    }
    const char *tokens="#---";
    const unsigned char *data=NULL;
    unsigned count=0;
    if(n==12){
        memcpy(cmd,b,12);
        if(!memcmp(cmd,"PARA",4))return n;
        if(!memcmp(cmd,"CAPA",4)){
            data=(const uint8_t*)(mode==RGB?"#FMTLISTRAW #---":"#FMTLISTJPG #---");
            count=strlen((const char*)data);
        }else if(!memcmp(cmd,"IMG ",4)){
            data=mode==RGB?rgb:jpeg;
            count=mode==RGB?sizeof rgb:jlen-(mode==SHORT);
            tokens="#psti0000064d003i0000064#peni0000064i0000064#---";
            if(mode==CANCEL)cancel=true;
            if(mode==TIMEOUT)return n;
        }else if(!memcmp(cmd,"FIN ",4))finished++;
        else if(!memcmp(cmd,"CAN ",4))stopped++;
        else if(!memcmp(cmd,"INFO",4)&&mode==BUSY)tokens="#nrdBUSY";
    }else{
        assert(!memcmp(cmd,"PARA",4)&&n<sizeof params);
        memcpy(params,b,n);params[n]=0;
        assert(strstr(params,mode==RGB?"#FMTRAW ":"#FMTJPG "));
        assert(strstr(params,"#RSMd150#RSSd150"));
        if(mode==REJECT)tokens="#parFAIL";
    }
    memset(queue,0,64);
    snprintf((char*)queue,64,"%.4sx%07x%s",cmd,count,tokens);
    if(mode==BAD&&!memcmp(cmd,"IMG ",4)){queue[6]=63;count=0;}
    if(count)memcpy(queue+64,data,count);
    end=64+count;return n;
}
static int read_cmd(void *ctx,uint8_t *b,size_t n,int ms){
    if(begin==end)return -1;
    if(n>end-begin)n=end-begin;
    if(begin>=64&&n>137)n=137;
    memcpy(b,queue+begin,n);begin+=n;return n;
}
static void delay(void *ctx,int ms){}
int main(void){
    pixma_io_t io={write_cmd,read_cmd,delay,NULL};
    pixma_params_t p={.w=64,.h=64,.dpi=150};
    jpeg_enc_t *enc=jpeg_enc_create(64,64,85,150,store,NULL);
    assert(enc);
    for(int i=0;i<64;i++){
        unsigned char *r=rgb+195*i;
        for(int k=0;k<64;k++){r[3*k]=230;r[3*k+1]=30;r[3*k+2]=50;}
        assert(!jpeg_enc_add_line(enc,r));
    }
    assert(!jpeg_enc_finish(enc));jpeg_enc_free(enc);
    jlen=size;memcpy(jpeg,out,size);
    for(mode=JPEG;mode<=TIMEOUT;mode++){
        int stage,lines;
        size=begin=end=0;cancel=false;finished=stopped=0;
        const char *err=et_scan(&io,&p,store,&cancel,&lines,&stage);
        assert((err==NULL)==(mode<=RGB));
        assert(finished==(mode!=NAK));
        if(mode==CANCEL||mode==SHORT||mode==BAD||mode==TIMEOUT)assert(stopped==1);
        if(!err){
            assert(lines==64&&size==jlen&&!memcmp(out,jpeg,size));
            FILE *f=fopen(mode==RGB?"raw.jpg":"direct.jpg","wb");assert(f);
            fwrite(out,1,size,f);fclose(f);
        }
    }
    puts("PASS 10 Epson scanner simulations");
}
pixma_io_t et_mock_usb(void){
    FILE *f=fopen(getenv("CARD_JPG")?getenv("CARD_JPG"):"out/card.jpg","rb");assert(f);
    jlen=fread(jpeg,1,sizeof jpeg,f);fclose(f);assert(jlen>0);
    return (pixma_io_t){write_cmd,read_cmd,delay,NULL};
}
