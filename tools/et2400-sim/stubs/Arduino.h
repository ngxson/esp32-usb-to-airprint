#pragma once
#include <string>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <cassert>
#define INPUT_PULLUP 0
#define WIFI_STA 1
#define ARDUINO_EVENT_WIFI_STA_DISCONNECTED 2
struct String: public std::string{
 using std::string::string;
 bool reserve(size_t n){std::string::reserve(n);return true;}
 void toCharArray(char*b,size_t n){snprintf(b,n,"%s",c_str());}
 void toLowerCase(){std::transform(begin(),end(),begin(),::tolower);}
 int indexOf(char c){return (int)find(c);}
 void remove(int n){erase(n);}
};
struct IP{operator uint32_t(){return 1;} String toString(){return "127.0.0.1";}};
inline uint32_t ticks=10000;
inline bool down=false;
inline uint32_t millis(){return ticks;}
inline void delay(uint32_t n){ticks+=n;}
inline uint64_t esp_timer_get_time(){return (uint64_t)ticks*1000;}
inline void pinMode(int,int){}
inline bool digitalRead(int){return !down;}
inline uint32_t esp_random(){return 123456;}
struct {void restart(){throw 1;}} ESP;
struct {void println(const char*){} template<class... T>void printf(T...){} } Serial;
struct WiFiEventInfo_t{struct {int reason;}wifi_sta_disconnected;};
using WiFiEvent_t=int;
struct Network{
 String name="Original"; bool live=true;
 void persistent(bool){} void setHostname(const char*){} void mode(int){} void setSleep(bool){}void setAutoReconnect(bool){}
 template<class T>void onEvent(T,int){}
 bool isConnected(){return live;}
 IP localIP(){return {};} IP softAPIP(){return {};}
 bool softAP(const char*,const char*){return true;}
 void softAPdisconnect(bool){} void disconnect(bool,bool){live=false;}
 void begin(const char*s,const char*){name=s;live=name!="Bad";}
 String SSID(){return name;}
} WiFi;
static bool failWrite=false;
static unsigned char nv[128]={};
static size_t nvLen=0;
static int outcome=0,stored=300;
struct Preferences{
 bool begin(const char*,bool){return true;}void end(){}
 size_t getBytesLength(const char*){return nvLen;}
 size_t getBytes(const char*,void*buf,size_t n){memcpy(buf,nv,n);return nvLen;}
 size_t putBytes(const char*,void*buf,size_t n){if(failWrite)return 0;memcpy(nv,buf,n);return nvLen=n;}
 int getUShort(const char*,int){return stored;}
 bool putUShort(const char*,int n){stored=n;return true;}
 int getUChar(const char*,int){return outcome;}
 void putUChar(const char*,int n){outcome=n;}
 String getString(const char*,const char*){return "Original";}
};
