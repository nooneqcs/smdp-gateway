#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <time.h>
#include <sys/socket.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <unistd.h>
int main(int argc,char**argv){
    if(argc<3){printf("usage: %s file.pcap dev [rate=0] [tickgap_us=0]\n",argv[0]);return 1;}
    const char* dev=argv[2]; double rate=argc>3?atof(argv[3]):0;
    uint64_t tickgap=argc>4?strtoull(argv[4],nullptr,10):0; uint64_t maxticks=argc>5?strtoull(argv[5],nullptr,10):0; long ticks_sent=0;
    FILE* f=fopen(argv[1],"rb"); if(!f){perror("open");return 1;}
    uint8_t gh[24]; if(fread(gh,24,1,f)!=1){printf("bad pcap\n");return 1;}
    uint32_t net; memcpy(&net,gh+20,4);
    int fd=socket(AF_PACKET,SOCK_RAW,htons(ETH_P_ALL)); if(fd<0){perror("socket(root?)");return 1;}
    unsigned idx=if_nametoindex(dev); if(!idx){perror("if_nametoindex");return 1;}
    uint8_t smac[6]={0}; { char p[128]; snprintf(p,sizeof p,"/sys/class/net/%s/address",dev);
        FILE* m=fopen(p,"r"); if(m){unsigned a,b,c,d,e,g; if(fscanf(m,"%x:%x:%x:%x:%x:%x",&a,&b,&c,&d,&e,&g)==6){smac[0]=a;smac[1]=b;smac[2]=c;smac[3]=d;smac[4]=e;smac[5]=g;} fclose(m);} }
    const uint8_t dmac[6]={0x01,0x00,0x5e,0x00,0x00,0x01};
    sockaddr_ll sll{}; sll.sll_family=AF_PACKET; sll.sll_ifindex=(int)idx; sll.sll_halen=6; memcpy(sll.sll_addr,dmac,6);
    uint64_t interval = rate>0 ? (uint64_t)(1e9/rate):0;
    timespec next{}; clock_gettime(CLOCK_MONOTONIC,&next);
    uint8_t hdr[16], buf[4096], frame[4200]; long sent=0; bool first=true;
    while(fread(hdr,16,1,f)==1){
        uint32_t incl; memcpy(&incl,hdr+8,4); if(incl>sizeof buf) incl=sizeof buf;
        if(fread(buf,1,incl,f)!=incl) break;
        bool eth = (incl>=14 && buf[12]==0x08 && buf[13]==0x00);
        size_t fl;
        if(eth){ memcpy(frame,buf,incl); fl=incl; }
        else { memcpy(frame,dmac,6); memcpy(frame+6,smac,6); frame[12]=0x08; frame[13]=0x00; memcpy(frame+14,buf,incl); fl=14+incl; }
        if(first){ printf("net=%u first4=%02x%02x%02x%02x eth_hdr=%d len=%zu\n",net,buf[0],buf[1],buf[2],buf[3],(int)eth,fl); first=false; }
        { int off=-1;
          if(eth){ if(incl>=42){ int ihl=(buf[14]&0x0f)*4; off=14+ihl+8; } }
          else   { if(incl>=28){ int ihl=(buf[0]&0x0f)*4; off=ihl+8; } }
          sendto(fd,frame,fl,0,(sockaddr*)&sll,sizeof sll); ++sent;
          if(off>0 && (uint32_t)off<incl && (buf[off]&0x10)==0){ ++ticks_sent;
              if(tickgap) usleep(tickgap); } }
        if(maxticks && (uint64_t)ticks_sent>=maxticks) break;
        if(interval){ next.tv_nsec+=interval; if(next.tv_nsec>=1000000000){next.tv_sec++;next.tv_nsec-=1000000000;}
            clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&next,nullptr); }
    }
    printf("sent=%ld network=%u ticks=%ld tickgap=%llu\n",sent,net,ticks_sent,(unsigned long long)tickgap);
    return 0;
}
