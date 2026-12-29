/* SyncLight live Ambilight + local diagnostics, v0.2 dashboard.
 * Replace tests/ambilight/ambilight_test.c. Reuses usb_frame.h unchanged. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define LIVE_PORT 7520
#define DASH_PORT 7521
#define STOP_PATH "/data/ambilight.stop"
#define KEY_PATH "/data/ambilight-dashboard.key"

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

typedef struct {
    uint64_t start, last_frame, frames, updates, reports, bytes;
    unsigned decode_errors, usb_errors;
    int stream, decoder, usb, width, height;
    int brightness, limit, paused, stop, shutdown, controls;
    uint8_t zones[30][3];
} stats_t;

static pthread_mutex_t stats_mutex = PTHREAD_MUTEX_INITIALIZER;
static stats_t stats = {.brightness=33,.limit=30};
static char key[65];

static stats_t snapshot(void) {
    pthread_mutex_lock(&stats_mutex);
    stats_t copy = stats;
    pthread_mutex_unlock(&stats_mutex);
    return copy;
}

static int stop_requested(void) { return snapshot().stop; }

static int send_all(int fd, const void *buf, size_t len) {
    const char *p = buf;
    while (len) {
        ssize_t n = send(fd,p,len,0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n; len -= (size_t)n;
    }
    return 0;
}

static int set_timeouts(int fd, int seconds) {
    struct timeval t = {seconds,0};
    return setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&t,sizeof t) ||
           setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&t,sizeof t);
}

static int read_headers(int fd, char *buf, size_t cap) {
    size_t n = 0;
    while (n+1 < cap) {
        ssize_t r = recv(fd,buf+n,1,0);
        if (r < 0 && errno == EINTR) continue;
        if (r != 1) return -1;
        n++;
        if (n>=4 && !memcmp(buf+n-4,"\r\n\r\n",4)) {
            buf[n]=0; return 0;
        }
    }
    return -1;
}

static int header_value(const char *req,const char *name,char *out,size_t cap) {
    size_t len=strlen(name);
    const char *p=strstr(req,"\r\n");
    if(!p) return -1;
    p+=2;
    while(*p && strncmp(p,"\r\n",2)) {
        const char *end=strstr(p,"\r\n");
        if(!end) return -1;
        if((size_t)(end-p)>len && !strncasecmp(p,name,len) && p[len]==':') {
            p+=len+1;
            while(p<end && (*p==' '||*p=='\t'))p++;
            size_t n=(size_t)(end-p);
            if(n>=cap)return -1;
            memcpy(out,p,n);out[n]=0;return 0;
        }
        p=end+2;
    }
    return -1;
}

static void init_key(void) {
    FILE *f=fopen(KEY_PATH,"r");
    if(f) {
        if(fgets(key,sizeof key,f)) key[strcspn(key,"\r\n")]=0;
        fclose(f);
    }
    if(strlen(key)<16) {
        unsigned char random[16];
        int fd=open("/dev/urandom",O_RDONLY);
        size_t n=0;
        if(fd>=0) {
            while(n<sizeof random) {
                ssize_t r=read(fd,random+n,sizeof random-n);
                if(r<0&&errno==EINTR)continue;
                if(r<=0)break;
                n+=(size_t)r;
            }
            close(fd);
        }
        if(n==sizeof random) {
            for(size_t i=0;i<sizeof random;i++) snprintf(key+i*2,3,"%02x",random[i]);
            int kfd=open(KEY_PATH,O_WRONLY|O_CREAT|O_TRUNC,0600);
            if(kfd>=0) {
                FILE *k=fdopen(kfd,"w");
                if(k){fprintf(k,"%s\n",key);fclose(k);}else close(kfd);
            }
        } else key[0]=0;
    }
    pthread_mutex_lock(&stats_mutex);
    stats.controls=strlen(key)>=16;
    pthread_mutex_unlock(&stats_mutex);
    if(snapshot().controls) printf("Dashboard key: %s\n",key);
    else printf("Dashboard read-only: create %s with a private key of 16-64 characters, then relaunch.\n",KEY_PATH);
}

static void reply(int fd,int code,const char *reason,const char *type,const char *body) {
    char header[512];
    int n=snprintf(header,sizeof header,
        "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n",
        code,reason,type,strlen(body));
    if(n>0&&(size_t)n<sizeof header && !send_all(fd,header,(size_t)n))
        send_all(fd,body,strlen(body));
}

static void status_reply(int fd) {
    stats_t s=snapshot();
    uint64_t now=now_ms();
    char body[3072]; int n=snprintf(body,sizeof body,
        "{\"uptime_ms\":%llu,\"frames\":%llu,\"updates\":%llu,\"reports\":%llu,"
        "\"bytes\":%llu,\"decode_errors\":%u,\"usb_errors\":%u,\"stream\":%d,"
        "\"decoder\":%d,\"usb\":%d,\"width\":%d,\"height\":%d,\"brightness\":%d,"
        "\"limit\":%d,\"paused\":%d,\"controls\":%d,\"frame_age_ms\":%lld,\"zones\":[",
        (unsigned long long)(now-s.start),(unsigned long long)s.frames,(unsigned long long)s.updates,
        (unsigned long long)s.reports,(unsigned long long)s.bytes,s.decode_errors,s.usb_errors,
        s.stream,s.decoder,s.usb,s.width,s.height,s.brightness,s.limit,s.paused,s.controls,
        s.last_frame?(long long)(now-s.last_frame):-1LL);
    if(n<0||(size_t)n>=sizeof body)return;
    size_t pos=(size_t)n;
    for(int i=0;i<30;i++){
        n=snprintf(body+pos,sizeof body-pos,"%s[%u,%u,%u]",i?",":"",
            s.zones[i][0],s.zones[i][1],s.zones[i][2]);
        if(n<0||(size_t)n>=sizeof body-pos)return;
        pos+=(size_t)n;
    }
    if(pos+3>=sizeof body)return;
    memcpy(body+pos,"]}",3);
    reply(fd,200,"OK","application/json",body);
}

static int parse_int(const char *s,int min,int max,int *out) {
    char *end=NULL;
    long v=strtol(s,&end,10);
    if(end==s||*end||v<min||v>max)return -1;
    *out=(int)v;return 0;
}

static int allowed_peer(uint32_t ip) {
    return (ip>>24)==127 || (ip>>24)==10 || (ip>>20)==0xac1 || (ip>>16)==0xc0a8;
}

static const char dashboard_html[] =
"<!doctype html>\n"
"<html lang=\"en\">\n"
"<head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
"<title>SyncLight | Live diagnostics</title>\n"
"<style>\n"
":root{color-scheme:dark;--bg:#0b1019;--panel:#131c29;--line:#243247;--muted:#9baac1;--text:#ebf0f8;--green:#52e6a4;--blue:#7ca8ff}\n"
"*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:14px system-ui,sans-serif}main{max-width:1050px;margin:auto;padding:28px 18px 50px}h1{font-size:27px;letter-spacing:-1px;margin:0}h2{margin:0 0 14px;font-size:17px}p{color:var(--muted);line-height:1.5}header{display:flex;justify-content:space-between;align-items:center;margin-bottom:24px;gap:15px}.status{display:inline-flex;align-items:center;gap:8px;border:1px solid var(--line);border-radius:30px;padding:8px 12px;color:var(--muted);white-space:nowrap}.dot{height:9px;width:9px;background:#8b96a8;border-radius:50%}.online .dot{background:var(--green);box-shadow:0 0 10px #52e6a4}.grid{display:grid;grid-template-columns:repeat(4,1fr);gap:12px}.card,.panel{background:var(--panel);border:1px solid var(--line);border-radius:14px;padding:17px}.label,small{color:var(--muted);font-size:12px}.number{font-size:29px;font-weight:650;font-variant-numeric:tabular-nums;line-height:1.5}.two{display:grid;grid-template-columns:1.15fr 1fr;gap:14px;margin-top:14px}.panel{margin-bottom:14px}.track{height:72px;display:flex;align-items:end;gap:3px;margin:14px 0 0}.bar{background:var(--blue);flex:1;min-width:1px;border-radius:3px 3px 0 0}.legend{display:flex;justify-content:space-between;color:var(--muted);font-size:12px}.preview{display:grid;grid-template-columns:15px 1fr 15px;grid-template-rows:15px 150px;gap:5px;margin:20px 0}.zones{display:flex;gap:3px}.zones.top{grid-area:1/2}.zones.left{grid-area:2/1;flex-direction:column}.zones.right{grid-area:2/3;flex-direction:column}.zone{flex:1;border-radius:3px;background:#212b39;border:1px solid #ffffff14}.screen{grid-area:2/2;border:1px solid #344156;border-radius:8px;display:grid;place-content:center;text-align:center;background:#0a1019;color:var(--muted)}.details>div{display:flex;justify-content:space-between;border-bottom:1px solid var(--line);padding:10px 0;gap:10px}.details>div:last-child{border:0}.good{color:var(--green)}.muted{color:var(--muted)}.control{display:flex;align-items:center;justify-content:space-between;gap:10px;margin:16px 0}input[type=range]{width:55%;accent-color:var(--blue)}input[type=password]{background:#0b1019;border:1px solid var(--line);border-radius:8px;color:var(--text);padding:11px;width:100%}button{border:1px solid #385171;border-radius:8px;padding:10px 14px;background:#1e3450;color:var(--text);font:inherit;cursor:pointer}button:hover{filter:brightness(1.2)}button:disabled{opacity:.4;cursor:not-allowed}.danger{color:#ffc5c5;background:#40232e;border-color:#783c49}.buttons{display:flex;gap:8px;flex-wrap:wrap;margin-top:16px}.note{font-size:12px;color:var(--muted);margin:12px 0 0;min-height:18px}.warn{color:#ffd48c}footer{color:var(--muted);font-size:12px;text-align:center}@media(max-width:750px){.grid{grid-template-columns:repeat(2,1fr)}.two{grid-template-columns:1fr}main{padding-top:18px}.number{font-size:25px}}\n"
"</style></head>\n"
"<body><main><header><div><h1>SyncLight</h1><div class=\"label\">PS5 / live diagnostics</div></div><div id=\"connection\" class=\"status\"><span class=\"dot\"></span><span id=\"state\">Connecting</span></div></header>\n"
"<section class=\"grid\">\n"
"<div class=\"card\"><div class=\"label\">Decode FPS</div><div class=\"number\" id=\"decode\">--</div><small>Live H.264 frames</small></div>\n"
"<div class=\"card\"><div class=\"label\">LED refresh FPS</div><div class=\"number\" id=\"ledfps\">--</div><small>Successful colour updates</small></div>\n"
"<div class=\"card\"><div class=\"label\">Incoming bitrate</div><div class=\"number\" id=\"bitrate\">--</div><small>Mbps</small></div>\n"
"<div class=\"card\"><div class=\"label\">Uptime</div><div class=\"number\" id=\"uptime\">--</div><small>Ambilight process</small></div>\n"
"</section>\n"
"<div class=\"two\"><div>\n"
"<section class=\"panel\"><h2>Decode performance</h2><div class=\"track\" id=\"chart\"></div><div class=\"legend\"><span>Last 40 samples</span><span id=\"chartScale\">60 FPS</span></div></section>\n"
"<section class=\"panel\"><h2>LED colour output</h2><div class=\"preview\"><div class=\"zones top\" id=\"top\"></div><div class=\"zones left\" id=\"left\"></div><div class=\"zones right\" id=\"right\"></div><div class=\"screen\"><strong>60 LEDs</strong><small>30 colour zones</small></div></div><div class=\"label\">Latest successfully transmitted colours. Not a hardware feedback sensor.</div></section>\n"
"<section class=\"panel\"><h2>Diagnostics</h2><div class=\"details\">\n"
"<div>Stream <strong id=\"stream\">--</strong></div><div>Decoder <strong id=\"decoder\">--</strong></div><div>USB strip <strong id=\"usb\">--</strong></div><div>Resolution <strong id=\"resolution\">--</strong></div><div>Decoded frames <strong id=\"frames\">--</strong></div><div>LED updates <strong id=\"updates\">--</strong></div><div>USB reports sent <strong id=\"reports\">--</strong></div><div>Decode / USB errors <strong id=\"errors\">--</strong></div><div>Last frame age <strong id=\"age\">--</strong></div></div></section>\n"
"</div><div>\n"
"<section class=\"panel\"><h2>Lighting controls</h2><p>Enter the dashboard key from <code>/data/ambilight-live.log</code> to change settings.</p><input id=\"key\" type=\"password\" placeholder=\"Dashboard key\" autocomplete=\"off\"><div class=\"control\"><label for=\"brightness\">Brightness <strong id=\"brightVal\">33%</strong></label><input id=\"brightness\" type=\"range\" min=\"0\" max=\"33\" value=\"33\"></div><div class=\"control\"><label for=\"limit\">LED refresh limit <strong id=\"limitVal\">30 FPS</strong></label><input id=\"limit\" type=\"range\" min=\"5\" max=\"30\" value=\"30\"></div><div class=\"buttons\"><button data-command=\"pause\">Blackout</button><button data-command=\"resume\">Resume</button><button class=\"danger\" data-command=\"stop\">Stop sync service</button></div><p class=\"note\" id=\"notice\" role=\"status\"></p></section>\n"
"<section class=\"panel\"><h2>Session</h2><div class=\"details\"><div>Lighting <strong id=\"lighting\">--</strong></div><div>Target refresh <strong id=\"target\">--</strong></div><div>Control access <strong id=\"authState\">--</strong></div></div><p class=\"note\">Stopping releases the LED strip and closes this dashboard. PBS capture is unaffected. Launch Ambilight again to restart.</p></section>\n"
"</div></div><footer>Local network only • PBS stream :7520 • SyncLight dashboard :7521</footer></main>\n"
"<script>\n"
"(() => {\n"
"const $=s=>document.getElementById(s), set=(id,v)=>$(id).textContent=v;\n"
"const seq=[...Array(7).keys()], top=[...Array(16).keys()].map(i=>22-i), left=[...Array(7).keys()].map(i=>23+i), right=seq.reverse(), dots={};\n"
"for(const [id,arr] of [['top',top],['left',left],['right',right]]) for(const n of arr){const d=document.createElement('div');d.className='zone';dots[n]=d;$(id).append(d)}\n"
"let prev=null,history=[],online=false,busy=false,locked=false;\n"
"function fmt(n){return Number(n).toLocaleString()}\n"
"function uptime(ms){let s=Math.floor(ms/1000);return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')}\n"
"function chart(f){history.push(Math.max(0,f));if(history.length>40)history.shift();const max=Math.max(60,...history);$('chart').replaceChildren(...history.map(x=>{const b=document.createElement('div');b.className='bar';b.style.height=(x/max*100)+'%';b.title=x.toFixed(1)+' FPS';return b}));set('chartScale',Math.ceil(max)+' FPS')}\n"
"function enabled(){for(const el of document.querySelectorAll('button[data-command],input[type=range]')) el.disabled=!online||busy||locked}\n"
"async function poll(){\n"
"try{let r=await fetch('/api/status',{cache:'no-store'});if(!r.ok)throw Error('offline');let s=await r.json();online=true;locked=!s.controls;\n"
"$('connection').classList.add('online');set('state',s.paused?'Blackout':s.decoder?'Live':'Starting');\n"
"if(prev&&s.uptime_ms>prev.uptime_ms){let dt=(s.uptime_ms-prev.uptime_ms)/1000, fps=(s.frames-prev.frames)/dt;set('decode',fps.toFixed(1));set('ledfps',((s.updates-prev.updates)/dt).toFixed(1));set('bitrate',((s.bytes-prev.bytes)*8/dt/1e6).toFixed(2));chart(fps)}\n"
"prev=s;set('uptime',uptime(s.uptime_ms));set('frames',fmt(s.frames));set('updates',fmt(s.updates));set('reports',fmt(s.reports));set('errors',s.decode_errors+' / '+s.usb_errors);set('resolution',s.width?s.width+' × '+s.height:'--');set('age',s.frame_age_ms<0?'--':s.frame_age_ms+' ms');set('stream',s.stream?'Connected':'Disconnected');set('decoder',s.decoder?'Ready':'Starting');set('usb',s.usb?'Claimed':'Disconnected');set('lighting',s.paused?'Blackout':'Screen sync');set('target',s.limit+' FPS');set('authState',s.controls?'Key required':'Read-only');if(!busy&&document.activeElement!==$('brightness')){$('brightness').value=s.brightness;set('brightVal',s.brightness+'%')}if(!busy&&document.activeElement!==$('limit')){$('limit').value=s.limit;set('limitVal',s.limit+' FPS')}\n"
"s.zones.forEach((c,i)=>{if(dots[i])dots[i].style.background='rgb('+c.join(',')+')'});enabled();\n"
"}catch(e){online=false;prev=null;$('connection').classList.remove('online');set('state','Offline');enabled()}\n"
"finally{setTimeout(poll,1000)}\n"
"}\n"
"async function command(path){if(!$('key').value){set('notice','Enter your dashboard key first.');return}busy=true;enabled();try{let r=await fetch('/api/'+path,{method:'POST',headers:{'X-SyncLight-Key':$('key').value}});if(!r.ok)throw Error(r.status===403?'Incorrect key or controls disabled.':'Request failed: '+r.status);set('notice',path==='stop'?'Stop requested. Dashboard will close.':'Setting applied.')}catch(e){set('notice',e.message)}finally{busy=false;enabled()}}\n"
"for(const b of document.querySelectorAll('[data-command]'))b.onclick=()=>{if(b.dataset.command!=='stop'||confirm('Stop Ambilight and release the LED strip?'))command(b.dataset.command)}\n"
"$('brightness').oninput=e=>set('brightVal',e.target.value+'%');$('brightness').onchange=e=>command('brightness/'+e.target.value);\n"
"$('limit').oninput=e=>set('limitVal',e.target.value+' FPS');$('limit').onchange=e=>command('limit/'+e.target.value);\n"
"enabled();poll();\n"
"})();\n"
"</script></body></html>\n"
;

static void handle_client(int fd) {
    char request[4096],method[8],path[192];
    if(read_headers(fd,request,sizeof request)||
       sscanf(request,"%7s %191s",method,path)!=2) {
        reply(fd,400,"Bad Request","text/plain","Bad request");return;
    }
    /* Browsers may append tracking parameters to read-only URLs. */
    if(!strcmp(method,"GET")){
        char *query=strchr(path,'?');
        if(query)*query=0;
    }
    if(!strcmp(method,"GET")&&!strcmp(path,"/")){
        reply(fd,200,"OK","text/html; charset=utf-8",dashboard_html);return;
    }
    if(!strcmp(method,"GET")&&!strcmp(path,"/api/status")){
        status_reply(fd);return;
    }
    if(strcmp(method,"POST")){
        reply(fd,404,"Not Found","text/plain","Not found");return;
    }
    char supplied[100];
    if(!snapshot().controls||header_value(request,"X-SyncLight-Key",supplied,sizeof supplied)||strcmp(supplied,key)){
        reply(fd,403,"Forbidden","text/plain","Key required");return;
    }
    int accepted=1,v;
    pthread_mutex_lock(&stats_mutex);
    if(!strcmp(path,"/api/pause")) stats.paused=1;
    else if(!strcmp(path,"/api/resume"))stats.paused=0;
    else if(!strncmp(path,"/api/brightness/",16)&&!parse_int(path+16,0,33,&v))stats.brightness=v;
    else if(!strncmp(path,"/api/limit/",11)&&!parse_int(path+11,5,30,&v))stats.limit=v;
    else if(!strcmp(path,"/api/stop")){ /* acknowledge before requesting shutdown */ }
    else accepted=0;
    pthread_mutex_unlock(&stats_mutex);
    if(!accepted){reply(fd,400,"Bad Request","text/plain","Invalid setting");return;}
    reply(fd,200,"OK","application/json","{\"ok\":true}");
    if(!strcmp(path,"/api/stop")){
        pthread_mutex_lock(&stats_mutex);stats.stop=1;pthread_mutex_unlock(&stats_mutex);
    }
}

static void *dashboard_thread(void *arg) {
    (void)arg;
    int listener=socket(AF_INET,SOCK_STREAM,0);
    if(listener<0){printf("Dashboard listen socket failed\n");return NULL;}
    int yes=1;
    setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes);
    struct sockaddr_in address;
    memset(&address,0,sizeof address);
#ifdef __FreeBSD__
    address.sin_len=sizeof address;
#endif
    address.sin_family=AF_INET;
    address.sin_port=htons(DASH_PORT);
    address.sin_addr.s_addr=htonl(INADDR_ANY);
    if(bind(listener,(struct sockaddr *)&address,sizeof address)||listen(listener,4)){
        printf("Dashboard port %d unavailable: %d\n",DASH_PORT,errno);close(listener);return NULL;
    }
    printf("Dashboard listening on port %d\n",DASH_PORT);
    while(!snapshot().shutdown){
        fd_set fds;FD_ZERO(&fds);FD_SET(listener,&fds);
        struct timeval wait={0,250000};
        int r=select(listener+1,&fds,NULL,NULL,&wait);
        if(r<0){if(errno==EINTR)continue;break;}
        if(r==0)continue;
        struct sockaddr_in peer; socklen_t size=sizeof peer;
        int client=accept(listener,(struct sockaddr *)&peer,&size);
        if(client<0)continue;
        if(allowed_peer(ntohl(peer.sin_addr.s_addr))&&!set_timeouts(client,2))
            handle_client(client);
        close(client);
    }
    close(listener);
    return NULL;
}

#ifdef DASHBOARD_HOST_TEST
int main(void){
    signal(SIGPIPE,SIG_IGN);
    stats.start=now_ms();stats.controls=1;strcpy(key,"host-test-key-1234");
    stats.decoder=stats.stream=stats.usb=1;stats.width=1920;stats.height=1080;
    pthread_t thread;
    if(pthread_create(&thread,NULL,dashboard_thread,NULL))return 1;
    while(!stop_requested()){
        pthread_mutex_lock(&stats_mutex);
        stats.frames++;stats.updates++;stats.reports+=3;stats.bytes+=1024;stats.last_frame=now_ms();
        for(int i=0;i<30;i++)stats.zones[i][0]=stats.paused?0:stats.brightness;
        pthread_mutex_unlock(&stats_mutex);usleep(33000);
    }
    pthread_mutex_lock(&stats_mutex);stats.shutdown=1;pthread_mutex_unlock(&stats_mutex);
    pthread_join(thread,NULL);return 0;
}
#else
#include <dlfcn.h>
#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
#include <libavutil/error.h>
#include <libswscale/swscale.h>
#include "usb_frame.h"

typedef struct handle handle_t;
static int (*usb_init)(void);
static void (*usb_exit)(void);
static handle_t *(*usb_open)(uint16_t,uint16_t);
static void (*usb_close)(handle_t *);
static int (*usb_detach)(handle_t *,int);
static int (*usb_claim)(handle_t *,int);
static int (*usb_release)(handle_t *,int);
static int (*usb_interrupt)(handle_t *,unsigned char,unsigned char *,int,int *,unsigned int);

#define LOAD(var,name) do{if(!(*(void **)&var=dlsym(lib,name))){printf("ERROR: Missing %s\n",name);goto cleanup;}}while(0)

static int connect_stream(void) {
    int fd=socket(AF_INET,SOCK_STREAM,0);
    if(fd<0)return -1;
    if(set_timeouts(fd,3)){close(fd);return -1;}
    struct sockaddr_in addr;
    memset(&addr,0,sizeof addr);
#ifdef __FreeBSD__
    addr.sin_len=sizeof addr;
#endif
    addr.sin_family=AF_INET;
    addr.sin_port=htons(LIVE_PORT);
    addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(connect(fd,(struct sockaddr *)&addr,sizeof addr)){close(fd);return -1;}
    const char *request="GET /video.h264 HTTP/1.0\r\nHost: 127.0.0.1:7520\r\nConnection: close\r\n\r\n";
    char header[8192],encoding[128];
    int status=0;
    if(send_all(fd,request,strlen(request))||read_headers(fd,header,sizeof header)){
        close(fd);return -1;
    }
    sscanf(header,"HTTP/%*s %d",&status);
    printf("HTTP status: %d\n",status);
    if(status!=200||!header_value(header,"Transfer-Encoding",encoding,sizeof encoding)){
        close(fd);return -1;
    }
    return fd;
}

static int transmit(handle_t *h,uint8_t *rgb,uint8_t *sequence) {
    uint8_t reports[REPORT_COUNT][REPORT_SIZE];
    build_usb_frame(rgb,*sequence,reports);
    for(int i=0;i<REPORT_COUNT;i++){
        int done=0;
        int rc=usb_interrupt(h,1,reports[i],REPORT_SIZE,&done,500);
        pthread_mutex_lock(&stats_mutex);
        if(!rc&&done==REPORT_SIZE)stats.reports++;
        else stats.usb_errors++;
        pthread_mutex_unlock(&stats_mutex);
        if(rc||done!=REPORT_SIZE){printf("ERROR: USB report %d rc=%d bytes=%d\n",i+1,rc,done);return -1;}
    }
    *sequence=*sequence%254+1;
    pthread_mutex_lock(&stats_mutex);
    stats.updates++;
    for(int i=0;i<30;i++)for(int c=0;c<3;c++){
        int p=6+i*5+1+c;
        stats.zones[i][c]=reports[p/REPORT_SIZE][p%REPORT_SIZE];
    }
    pthread_mutex_unlock(&stats_mutex);
    return 0;
}

int main(void) {
    if(!freopen("/data/ambilight-live.log","w",stdout))return 1;
    setvbuf(stdout,NULL,_IONBF,0);
    signal(SIGPIPE,SIG_IGN);
    printf("SyncLight live dashboard started\n");
    int result=1,initialized=0,claimed=0,fd=-1,thread_started=0;
    uint8_t sequence=1;
    void *lib=NULL;handle_t *h=NULL;
    AVCodecContext *ctx=NULL;AVCodecParserContext *parser=NULL;AVFrame *frame=NULL;AVPacket *packet=NULL;
    struct SwsContext *sws=NULL;
    pthread_t web;
    uint8_t input[4096+AV_INPUT_BUFFER_PADDING_SIZE];
    uint8_t rgb[32*18*3+64]={0};

    stats.start=now_ms();
    init_key();
    if(!pthread_create(&web,NULL,dashboard_thread,NULL))thread_started=1;
    else printf("Dashboard thread unavailable; sync will run without it\n");

    fd=connect_stream();
    if(fd<0){printf("ERROR: Cannot connect to PBS on 7520\n");goto cleanup;}
    pthread_mutex_lock(&stats_mutex);stats.stream=1;pthread_mutex_unlock(&stats_mutex);

    lib=dlopen("libSceUsbd.sprx",RTLD_NOW);
    if(!lib){printf("ERROR: Cannot load USB library\n");goto cleanup;}
    LOAD(usb_init,"sceUsbdInit");
    LOAD(usb_exit,"sceUsbdExit");
    LOAD(usb_open,"sceUsbdOpenDeviceWithVidPid");
    LOAD(usb_close,"sceUsbdClose");
    LOAD(usb_detach,"sceUsbdDetachKernelDriver");
    LOAD(usb_claim,"sceUsbdClaimInterface");
    LOAD(usb_release,"sceUsbdReleaseInterface");
    LOAD(usb_interrupt,"sceUsbdInterruptTransfer");
    if(usb_init()<0){printf("ERROR: USB initialization failed\n");goto cleanup;}
    initialized=1;
    h=usb_open(0x1a86,0xfe07);
    if(!h){printf("ERROR: LED strip not found\n");goto cleanup;}
    usb_detach(h,0);
    if(usb_claim(h,0)){printf("ERROR: USB claim failed\n");goto cleanup;}
    claimed=1;
    pthread_mutex_lock(&stats_mutex);stats.usb=1;pthread_mutex_unlock(&stats_mutex);

    const AVCodec *codec=avcodec_find_decoder(AV_CODEC_ID_H264);
    if(!codec)goto cleanup;
    ctx=avcodec_alloc_context3(codec);
    parser=av_parser_init(AV_CODEC_ID_H264);
    frame=av_frame_alloc();packet=av_packet_alloc();
    if(!ctx||!parser||!frame||!packet||avcodec_open2(ctx,codec,NULL)<0){printf("ERROR: Decoder initialization failed\n");goto cleanup;}
    pthread_mutex_lock(&stats_mutex);stats.decoder=1;pthread_mutex_unlock(&stats_mutex);
    printf("Starting continuous PS5 Ambilight\n");

    uint64_t last_update=0,next_stop_check=0,last_log=0;
    while(!stop_requested()){
        uint64_t now=now_ms();
        if(now>=next_stop_check){
            if(access(STOP_PATH,F_OK)==0)break;
            next_stop_check=now+500;
        }
        ssize_t bytes=recv(fd,input,4096,0);
        if(bytes<0&&errno==EINTR)continue;
        if(bytes<=0){
            if(stop_requested())break;
            printf("ERROR: Stream interrupted: %zd errno=%d\n",bytes,errno);goto cleanup;
        }
        pthread_mutex_lock(&stats_mutex);stats.bytes+=(uint64_t)bytes;pthread_mutex_unlock(&stats_mutex);
        memset(input+bytes,0,AV_INPUT_BUFFER_PADDING_SIZE);
        uint8_t *data=input;int remaining=(int)bytes;
        while(remaining>0&&!stop_requested()){
            int used=av_parser_parse2(parser,ctx,&packet->data,&packet->size,
                data,remaining,AV_NOPTS_VALUE,AV_NOPTS_VALUE,0);
            if(used<0){pthread_mutex_lock(&stats_mutex);stats.decode_errors++;pthread_mutex_unlock(&stats_mutex);goto cleanup;}
            data+=used;remaining-=used;
            if(packet->size>0){
                int rc=avcodec_send_packet(ctx,packet);
                if(rc<0){
                    pthread_mutex_lock(&stats_mutex);stats.decode_errors++;pthread_mutex_unlock(&stats_mutex);
                }else{
                    while((rc=avcodec_receive_frame(ctx,frame))==0){
                        now=now_ms();
                        pthread_mutex_lock(&stats_mutex);
                        stats.frames++;stats.last_frame=now;stats.width=frame->width;stats.height=frame->height;
                        int paused=stats.paused,brightness=stats.brightness,limit=stats.limit;
                        pthread_mutex_unlock(&stats_mutex);
                        if(last_update&&now-last_update<(uint64_t)(1000/limit))continue;
                        last_update=now;
                        if(paused||!brightness)memset(rgb,0,sizeof rgb);
                        else{
                            sws=sws_getCachedContext(sws,frame->width,frame->height,frame->format,
                                32,18,AV_PIX_FMT_RGB24,SWS_BILINEAR,NULL,NULL,NULL);
                            if(!sws)goto cleanup;
                            uint8_t *dst[4]={rgb,NULL,NULL,NULL};
                            int stride[4]={32*3,0,0,0};
                            if(sws_scale(sws,(const uint8_t *const *)frame->data,frame->linesize,
                               0,frame->height,dst,stride)!=18)goto cleanup;
                            for(int i=0;i<32*18*3;i++)rgb[i]=(uint8_t)(rgb[i]*brightness/33);
                        }
                        if(transmit(h,rgb,&sequence))goto cleanup;
                        if(now-last_log>=10000){
                            stats_t s=snapshot();
                            printf("Frames: %llu | LED updates: %llu | USB errors: %u\n",
                              (unsigned long long)s.frames,(unsigned long long)s.updates,s.usb_errors);
                            last_log=now;
                        }
                    }
                    if(rc!=AVERROR(EAGAIN)&&rc!=AVERROR_EOF){
                        pthread_mutex_lock(&stats_mutex);stats.decode_errors++;pthread_mutex_unlock(&stats_mutex);
                    }
                }
            }
            if(!used&&!packet->size)break;
        }
    }
    printf("Graceful stop requested\n");
    result=0;
cleanup:
    /* Try one black frame on exit, then release the interface. */
    if(claimed){
        memset(rgb,0,sizeof rgb);
        if(transmit(h,rgb,&sequence))printf("Blackout on exit could not be sent\n");
        usb_release(h,0);
    }
    if(h)usb_close(h);
    if(initialized)usb_exit();
    if(lib)dlclose(lib);
    if(sws)sws_freeContext(sws);
    if(parser)av_parser_close(parser);
    avcodec_free_context(&ctx);av_frame_free(&frame);av_packet_free(&packet);
    if(fd>=0)close(fd);
    pthread_mutex_lock(&stats_mutex);stats.usb=stats.decoder=stats.stream=0;stats.shutdown=1;pthread_mutex_unlock(&stats_mutex);
    if(thread_started)pthread_join(web,NULL);
    stats_t s=snapshot();
    printf("Stopped: frames=%llu LED updates=%llu USB reports=%llu decode errors=%u USB errors=%u result=%d\n",
      (unsigned long long)s.frames,(unsigned long long)s.updates,(unsigned long long)s.reports,s.decode_errors,s.usb_errors,result);
    return result;
}
#endif
