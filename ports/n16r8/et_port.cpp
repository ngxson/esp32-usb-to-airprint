#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <atomic>
#include <mutex>
#include "esp_timer.h"
#include "esp_random.h"
#include "et_port.h"
extern "C" {
#include "usb_printer.h"
}
namespace {
struct Profile { char ssid[33], key[65]; };
struct Entry { const char* type; int job,code,dpi,pages; long long bytes; int ms; unsigned at; };
constexpr unsigned cap=24;
Entry entries[cap];
unsigned head;
std::mutex history,settings;
std::atomic<int> resolution{300},reason{0};
std::atomic<bool> pending{false},refresh{false},rescue{false};
std::atomic<int64_t> unlocked{0};
Profile candidate{};
char token[33],localName[40];
uint8_t result;
uint32_t queued,apTime;
unsigned nowSec(){return esp_timer_get_time()/1000000;}
bool online(){return WiFi.isConnected() && (uint32_t)WiFi.localIP()!=0;}
void unlock(){unlocked=esp_timer_get_time()+90000000LL;Serial.println("[WiFi] Wi-Fi settings available for 90 seconds");}
bool validHost(const char* value){
    String h(value); h.toLowerCase();
    int colon=h.indexOf(':'); if(colon>=0) h.remove(colon);
    return h==localName || (online() && h==WiFi.localIP().toString()) ||
           (rescue && h==WiFi.softAPIP().toString());
}
String snapshot(){
    String s; if(!s.reserve(3800)) return "{}";
    char buf[178];
    snprintf(buf,sizeof buf,"{\"version\":2,\"dpi\":%d,\"uptime\":%u,\"result\":%u,\"unlock\":%lld,\"token\":\"%s\",\"ssid\":\"",
             et_dpi(),nowSec(),result,(long long)std::max<int64_t>(0,(unlocked.load()-esp_timer_get_time())/1000000),token);
    s+=buf;
    String name=WiFi.SSID();
    for(size_t i=0;i<name.length();i++){
        snprintf(buf,sizeof buf,"%02x",(unsigned char)name[i]);s+=buf;
    }
    s+="\",\"log\":[";
    std::lock_guard<std::mutex> guard(history);
    for(unsigned i=0;i<cap && i<head;i++){
        auto &e=entries[(head-1-i)%cap];
        snprintf(buf,sizeof buf,"%s[\"%s\",%d,%d,%d,%d,%lld,%d,%u]",i?",":"",e.type,e.job,e.code,e.dpi,e.pages,e.bytes,e.ms,e.at);
        s+=buf;
    }
    s+="]}";return s;
}
void saveResult(uint8_t code){
    Preferences p;
    if(p.begin("et2400",false)){p.putUChar("outcome",code);p.end();}
}
void tryNetwork(){
    Profile next;
    {std::lock_guard<std::mutex> guard(settings);next=candidate;memset(&candidate,0,sizeof candidate);}
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false,false);
    delay(500);
    reason=0;
    WiFi.begin(next.ssid,next.key);
    uint32_t start=millis(),up=0;
    uint8_t outcome=2;
    while(millis()-start<45000){
        if(online() && WiFi.SSID()==next.ssid){
            if(!up)up=millis();
            if(millis()-up>=8000){
                Preferences p;
                outcome=4;
                if(p.begin("et2400",false)){
                    if(p.putBytes("network2",&next,sizeof next)==sizeof next)outcome=1;
                    p.end();
                }
                break;
            }
        }else up=0;
        delay(200);
    }
    if(outcome==2){
        int why=reason;
        if(why==202||why==15||why==204)outcome=3;
        if(why==201)outcome=5;
    }
    saveResult(outcome);
    Serial.printf("[WiFi] Wi-Fi test %s (code %d). The server will restart.\n",outcome==1?"completed":"did not save the new settings",outcome);
    delay(250);ESP.restart();
}
}
int et_dpi(){return resolution;}
bool et_maintenance(){return pending;}
void et_record(const char* type,int job,int code,int dpi,int pages,long long bytes,int ms){
    std::lock_guard<std::mutex> guard(history);
    entries[head++%cap]={type,job,code,dpi,pages,bytes,ms,nowSec()};
}
void et_init(const char *host){
    pinMode(0,INPUT_PULLUP);
    snprintf(localName,sizeof localName,"%s.local",host);
    WiFi.persistent(false);
    WiFi.setHostname(host);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    for(int i=0;i<4;i++)snprintf(token+8*i,9,"%08lx",(unsigned long)esp_random());
    Profile current{};
    Preferences p;
    if(p.begin("et2400",true)){
        if(p.getBytesLength("network2")!=sizeof current || p.getBytes("network2",&current,sizeof current)!=sizeof current){
            p.getString("ssid","").toCharArray(current.ssid,sizeof current.ssid);
            p.getString("key","").toCharArray(current.key,sizeof current.key);
        }
        resolution=p.getUShort("air_dpi",300)==600?600:300;
        result=p.getUChar("outcome",0);
        p.end();
    }
    current.ssid[32]=0;current.key[64]=0;
    WiFi.onEvent([](WiFiEvent_t,WiFiEventInfo_t info){
        reason=info.wifi_sta_disconnected.reason;
        if(!pending)et_record("wifi",0,reason.load(),0,0,0,0);
    },ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    if(current.ssid[0])WiFi.begin(current.ssid,current.key);
    else Serial.println("[WiFi] Type w to start the recovery network.");
    Serial.printf("[AirPrint] %d dpi | Wi-Fi result %u\n",et_dpi(),result);
}
bool et_poll(int key){
    static unsigned held=0;
    if(!digitalRead(0)){if(++held==12)unlock();}else held=0;
    if(key=='w' && !pending && !et_active() && !usb_printer_job_active(0)){
        char pass[20];
        snprintf(pass,sizeof pass,"%08lx%08lx",(unsigned long)esp_random(),(unsigned long)esp_random());
        if(WiFi.softAP("ET2400-Recovery",pass)){
            rescue=true;apTime=millis();unlock();
            Serial.printf("[WiFi] ET2400-Recovery | password %s | http://%s/ | 10 minutes\n",pass,WiFi.softAPIP().toString().c_str());
        }else Serial.println("[WiFi] The server cannot start the recovery network.");
    }
    if(rescue && !pending && millis()-apTime>=600000){WiFi.softAPdisconnect(true);rescue=false;}
    if(refresh.exchange(false))et_refresh();
    if(pending && millis()-queued>=1800 && !et_active() && !usb_printer_job_active(0))tryNetwork();
    return online() || rescue;
}
bool et_http(airprint_http_t* h,const char* method,const char* path){
    bool wifi=!strcmp(path,"/et/wifi"),dpi=!strcmp(path,"/et/dpi");
    if(!wifi && !dpi && strcmp(path,"/et/status"))return false;
    auto reply=[&](const char* status,const char* msg,const char* mime="text/plain"){
        airprint_http_send_ex(h,status,mime,"Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n",msg,strlen(msg));return true;
    };
    if(!validHost(airprint_http_host(h)))return reply("403 Forbidden","Use the IP address of the print server to open the dashboard.");
    if(!strcmp(method,"GET")&&!dpi&&!wifi){
        String body=snapshot();return reply("200 OK",body.c_str(),"application/json");
    }
    if(strcmp(method,"POST") || (!dpi&&!wifi))return reply("405 Method Not Allowed","Invalid request.");
    // POST body = 32-byte same-origin token, then ASCII dpi or SSID length + SSID + key.
    char body[132]={};
    int n=airprint_http_read_body(h,body,sizeof body);
    if(n<=32 || n>=int(sizeof body) || memcmp(body,token,32))return reply("403 Forbidden","Reload the page. Try again.");
    std::lock_guard<std::mutex> guard(settings);
    if(pending || et_active() || usb_printer_job_active(0))return reply("409 Conflict","Wait until the print server is ready.");
    if(dpi){
        if(n!=35 || (memcmp(body+32,"300",3) && memcmp(body+32,"600",3)))return reply("400 Bad Request","Select 300 or 600 dpi.");
        int value=body[32]=='3'?300:600;
        if(value!=et_dpi()){
            Preferences p;
            if(!p.begin("et2400",false) || !p.putUShort("air_dpi",value))return reply("500 Storage Error","The server did not save the resolution. See the serial log.");
            p.end();resolution=value;refresh=true;
        }
        return reply("200 OK","Saved");
    }
    if(unlocked.load()<=esp_timer_get_time())return reply("403 Forbidden","Hold BOOT for 2 seconds. Release BOOT. Try again.");
    int sl=(uint8_t)body[32],kl=n-33-sl;
    if(sl<1||sl>32||kl<0||kl>64||(kl>0&&kl<8)||memchr(body+33,0,n-33))
        return reply("400 Bad Request","Make sure that the network name and password have the correct length.");
    if(kl==64)for(int i=0;i<64;i++)if(!isxdigit((unsigned char)body[33+sl+i]))return reply("400 Bad Request","A 64-character key must be hexadecimal.");
    candidate={};memcpy(candidate.ssid,body+33,sl);memcpy(candidate.key,body+33+sl,kl);
    unlocked=0;queued=millis();pending=true;
    return reply("202 Accepted","Wi-Fi test in progress");
}
