// ET-2400 USB flatbed, ESC/I-2. Protocol reference: SANE epsonds
// (epsonds-io.c, epsonds-cmd.c, epsonds.c). No scanner data in log output.
#include "et_scan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const pixma_io_t *io;
    char header[65];
    unsigned left;
    uint8_t *buf;
} session;

static int receive(session *s, unsigned n) {
    for (int i=0;i<3;i++) {
        int got=s->io->read(s->io->ctx,s->buf,n,15000);
        if(got) return got;
    }
    return -1;
}
static bool send_bytes(session *s,const void *buf,size_t n){
    return s->io->write(s->io->ctx,buf,n,5000)==(int)n;
}
static const char *request(session *s,const char *cmd,const char *params){
    char q[13];
    unsigned len=params?(unsigned)strlen(params):0;
    snprintf(q,sizeof q,"%.4sx%07x",cmd,len);
    if(!send_bytes(s,q,12)||(len&&!send_bytes(s,params,len)))return "USB error. Make sure that the printer is on and connected.";
    if(receive(s,64)!=64)return "Incomplete ESC/I-2 reply. See the serial log.";
    memcpy(s->header,s->buf,64);
    s->header[64]=0;
    if(memcmp(s->header,cmd,4)||s->header[4]!='x')return "Incorrect scanner response. See the serial log.";
    unsigned n=0;
    for(int i=5;i<12;i++){
        unsigned c=(unsigned char)s->header[i];
        if(c>='0'&&c<='9')c-='0';
        else if((c|32)>='a'&&(c|32)<='f')c=(c|32)-'a'+10;
        else return "Invalid scanner block length.";
        n=n*16+c;
    }
    if(n>4194304)return "Scanner block exceeds 4 MiB.";
    s->left=n;
    if(strcmp(cmd,"IMG ")||strstr(s->header,"#err"))
        printf("[SCAN] %.4s %u %.52s\n",cmd,n,s->header+12);
    if(strstr(s->header,"#err"))return "Epson scanner error. See the serial log.";
    if(strstr(s->header,"#nrd"))return "The scanner is busy. Wait until the scanner is ready.";
    if(strstr(s->header,"#parFAIL"))return "Invalid scan settings. Select A4 at 150 dpi.";
    if(strstr(s->header,"#atnCAN"))return "Canceled at the scanner.";
    return NULL;
}
static int chunk(session *s){
    unsigned want=s->left>PIXMA_READ_CHUNK?PIXMA_READ_CHUNK:s->left;
    int n=receive(s,want);
    if(n<=0||(unsigned)n>want)return -1;
    s->left-=n;
    return n;
}
static const char *control(session *s,const char *cmd,const char *params,bool *jpg){
    const char *err=request(s,cmd,params);
    if(s->left>65536)return "Invalid control response size.";
    unsigned pos=0;
    char *caps=jpg?calloc(s->left+1,1):NULL;
    while(s->left){
        int n=chunk(s);
        if(n<0){free(caps);return "The scanner control transfer stopped.";}
        if(caps){memcpy(caps+pos,s->buf,n);pos+=n;}
    }
    if(jpg){
        const char *fmt=caps?strstr(caps,"#FMT"):NULL;
        if(!fmt)fmt=strstr(s->header,"#FMT");
        if(fmt){
            size_t span=strcspn(fmt+1,"#")+1;
            const char *raw=strstr(fmt,"RAW ");
            const char *j=strstr(fmt,"JPG ");
            *jpg=(j&&j<fmt+span)||!raw||raw>=fmt+span;
        }
    }
    free(caps);
    return err;
}
static int number(const char **p,const char *limit){
    if(*p>=limit)return -1;
    int k=**p=='i'?7:**p=='d'?3:0, v=0;
    if(!k||limit-*p<=k)return -1;
    ++*p;
    while(k--){unsigned c=(unsigned char)*(*p)++;if(c<'0'||c>'9')return -1;v=v*10+c-'0';}
    return v;
}
const char *et_scan(const pixma_io_t *io,const pixma_params_t *p,jpeg_write_fn emit,
                    volatile bool *cancel,volatile int *lines,int *stage){
    *lines=0; *stage=1;
    if(p->w<1||p->w>5104||p->h<1||p->h>7016||p->x<0||p->y<0||
       (p->dpi!=75&&p->dpi!=150&&p->dpi!=300&&p->dpi!=600))return "Invalid scan area or resolution.";
    session s={.io=io,.buf=malloc(PIXMA_READ_CHUNK)};
    if(!s.buf)return "Not enough USB memory. Reboot the print server.";
    bool locked=false,active=false,jpg=true,done=false;
    const char *err=NULL;
    jpeg_enc_t *enc=NULL;
    uint8_t *row=NULL;
    unsigned stride=p->w*3,used=0,total=0,tail=0;
    char params[160];
    int idle=0;
    if(*cancel){err="Canceled";goto end;}
    if(!send_bytes(&s,"\x1cX",2)||receive(&s,1)!=1){err="No reply to FS X on USB interface 0.";goto end;}
    printf("[SCAN] FS X reply %02x\n",s.buf[0]);
    if(s.buf[0]!=6){err="No ESC/I-2 connection. Wait until the scanner is ready.";goto end;}
    locked=true;
    *stage=2;
    if((err=control(&s,"INFO",NULL,NULL)))goto end;
    *stage=3;
    if((err=control(&s,"CAPA",NULL,&jpg)))goto end;
    *stage=4;
    if(!jpg){
        row=malloc(p->w*3);
        if(!row){err="Not enough memory for the image. Select 150 dpi.";goto end;}
        enc=jpeg_enc_create(p->w,p->h,85,p->dpi,emit,NULL);
        if(!enc){err="JPEG encoder error. Select 150 dpi.";goto end;}
    }
    snprintf(params,sizeof params,"#FB #COLC024%s#GMMUG18#RSMd%03d#RSSd%03d#BSZi1048576#ACQi%07di%07di%07di%07d",
        jpg?"#FMTJPG #JPGd085":"#FMTRAW ",p->dpi,p->dpi,p->x,p->y,p->w,p->h);
    printf("[SCAN] %s\n",params);
    if((err=control(&s,"PARA",params,NULL)))goto end;
    *stage=5;
    if(*cancel){err="Canceled";goto end;}
    if((err=control(&s,"TRDT",NULL,NULL)))goto end;
    active=true; *stage=6;
    for(unsigned blocks=0;blocks<32768&&!done;blocks++){
        if(*cancel){err="Canceled";goto end;}
        if((err=request(&s,"IMG ",NULL)))goto end;
        const char *pst=strstr(s.header,"#pst");
        if(pst&&!jpg){
            pst+=4;
            int width=number(&pst,s.header+64),pad=number(&pst,s.header+64);
            if(width<p->w||width>p->w+128||pad<0||pad>4096){err="Incorrect RGB row size.";goto end;}
            stride=3*width+pad;
        }
        done=strstr(s.header,"#pen")||strstr(s.header,"#lftd000");
        if(!s.left&&!done){
            if(++idle>600){err="No image after 60 seconds. Make sure the scanner is ready.";goto end;}
            io->sleep_ms(io->ctx,100);continue;
        }
        idle=0;
        while(s.left){
            int n=chunk(&s);
            if(n<0){err="USB transfer stopped. Make sure the printer is on and connected.";goto end;}
            if(total+(unsigned)n>160000000){err="Image exceeds transfer limit.";goto end;}
            if(!err&&!*cancel){
                if(jpg){
                    for(int k=0;k<n;k++){
                        tail=((tail<<8)|s.buf[k])&65535;
                        if(total+k==1&&tail!=0xffd8)err="The image does not have the JPEG format.";
                    }
                    if(!err&&emit(NULL,s.buf,n)<0)err="The scan buffer is full. Select a lower resolution.";
                }else{
                    unsigned off=0;
                    while(off<(unsigned)n){
                        unsigned k=stride-used;
                        if(k>(unsigned)n-off)k=n-off;
                        unsigned rgb=p->w*3;
                        if(used<rgb)memcpy(row+used,s.buf+off,k<rgb-used?k:rgb-used);
                        off+=k;used+=k;
                        if(used==stride){
                            used=0;
                            if(*lines<p->h){
                                if(jpeg_enc_add_line(enc,row)<0){err="The scan buffer is full. Select a lower resolution.";break;}
                                ++*lines;
                                if(!(*lines%64))io->sleep_ms(io->ctx,1);
                            }
                        }
                    }
                }
            }
            total+=n;
        }
        if(err)goto end;
    }
    if(*cancel){err="Canceled";goto end;}
    if(!done|| (jpg?(total<4||tail!=0xffd9):(*lines!=p->h||used))){err="Incomplete image. Try again at 150 dpi.";goto end;}
    active=false;
    if(enc&&jpeg_enc_finish(enc)<0)err="JPEG error. Select a lower resolution.";
    if(!err)*lines=p->h;
end:
    if(active)control(&s,"CAN ",NULL,NULL);
    if(locked){
        const char *finish=control(&s,"FIN ",NULL,NULL);
        if(!err&&finish){*stage=7;err=finish;}
    }
    printf("[SCAN] stage %d, %u image bytes, %s\n",*stage,total,err?err:"complete");
    jpeg_enc_free(enc);free(row);free(s.buf);
    return err;
}
