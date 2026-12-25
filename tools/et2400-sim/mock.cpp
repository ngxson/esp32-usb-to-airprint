#include "et_port.cpp"
void et_refresh(){}
extern "C" void mock_init(){
 et_init("et2400-test");
 Profile first={"Good","12345678"};
 candidate=first;
 try{tryNetwork();}catch(int){}
 assert(outcome==1 && nvLen==sizeof(Profile) && !strcmp((char*)nv,"Good"));
 strcpy(candidate.ssid,"Bad");
 try{tryNetwork();}catch(int){}
 assert(outcome==2 && !strcmp((char*)nv,"Good"));
 strcpy(candidate.ssid,"Other");failWrite=true;
 try{tryNetwork();}catch(int){}
 assert(outcome==4 && !strcmp((char*)nv,"Good"));
 failWrite=false;outcome=0;et_init("et2400-test");
 assert(WiFi.SSID()=="Good");
 fprintf(stderr,"PASS network trial, rollback, save failure, reload\n");
 if(getenv("UNLOCK"))unlock();
}
