#include <cstdio>
#include <cstring>
#include <vector>
#include "feed_assembler.h"
using namespace smdp;

static int fails=0;
#define CHECK(c) do{ if(!(c)){ printf("FAIL line %d: %s\n",__LINE__,#c); fails++; } }while(0)

struct Out{
    std::vector<int64_t> seq; std::vector<int> end;
    void operator()(const uint8_t*,uint32_t,bool e,int64_t no){ seq.push_back(no); end.push_back(e?1:0); }
};

static uint8_t buf[2048];
static void mk(int32_t no,uint8_t flag,int8_t type,int8_t center,uint16_t blen){
    MirpHeader h{}; h.Flag=flag; h.TypeID=type; h.Length=blen; h.PacketNo=no;
    h.TopicID=1000; h.CenterChangeNo=center; h.SnapTime=0;
    std::memcpy(buf,&h,sizeof(h));
    std::memset(buf+sizeof(h),0xAA,blen);
}
static uint32_t plen(uint16_t blen){ return (uint32_t)(sizeof(MirpHeader)+blen); }

int main(){
    // 1) 顺序 1..3
    { FeedAssembler fa; Out o;
      for(int i=1;i<=3;i++){ mk(i,0x01,0x01,0,10); fa.push(buf,plen(10),o); }
      CHECK(o.seq.size()==3); CHECK(o.seq[0]==1&&o.seq[2]==3);
      CHECK(fa.stats().delivered==3); CHECK(fa.stats().msg_end==3);
      // 2) 重复（A/B 第二路）
      mk(3,0x01,0x01,0,10);
      CHECK(fa.push(buf,plen(10),o)==FeedAssembler::RC_DUP);
      CHECK(o.seq.size()==3);
    }
    // 3) 乱序：基准 5 → 来 7（暂存）→ 来 6 → 依次放行 5,6,7
    { FeedAssembler fa; Out o;
      mk(5,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      CHECK(o.seq.size()==1 && o.seq[0]==5);
      mk(7,0x01,0x01,0,10); CHECK(fa.push(buf,plen(10),o)==FeedAssembler::RC_BUFFERED);
      CHECK(o.seq.size()==1);
      mk(6,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      CHECK(o.seq.size()==3); CHECK(o.seq[1]==6 && o.seq[2]==7);
    }
    // 4) 跳号：next=10 来 75（差 65 > WIN）→ lost=65, 放行 75
    { FeedAssembler fa; Out o;
      mk(9,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      mk(75,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      CHECK(fa.stats().lost==65); CHECK(fa.stats().gap_events==1);
      CHECK(o.seq.size()==2 && o.seq[1]==75);
    }
    // 5) 心跳：不参与编号
    { FeedAssembler fa; Out o;
      mk(100,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      mk(100,0x01,0x00,0,0);  CHECK(fa.push(buf,plen(0),o)==FeedAssembler::RC_HEARTBEAT);
      CHECK(fa.stats().heartbeat==1);
      mk(101,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      CHECK(o.seq.size()==2 && o.seq[1]==101);
    }
    // 6) 数据中心切换：RC_CENTER 后按新号重新起算
    { FeedAssembler fa; Out o;
      mk(100,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      mk(101,0x01,0x01,1,10); CHECK(fa.push(buf,plen(10),o)==FeedAssembler::RC_CENTER);
      CHECK(fa.stats().center_changes==1);
      mk(201,0x01,0x01,1,10); fa.push(buf,plen(10),o);
      CHECK(o.seq.size()==2 && o.seq[1]==201);
    }
    // 7) 消息跨包：0x11 后接 0x01 → 第一包 end=0，第二包 end=1
    { FeedAssembler fa; Out o;
      mk(1,0x11,0x01,0,10); fa.push(buf,plen(10),o);
      CHECK(o.seq.size()==1 && o.end[0]==0);
      mk(2,0x01,0x01,0,10); fa.push(buf,plen(10),o);
      CHECK(o.seq.size()==2 && o.end[1]==1);
      CHECK(fa.stats().msg_end==1);
    }
    // 8) topic 过滤
    { FeedAssembler fa; fa.set_topic(1001); Out o;
      mk(1,0x01,0x01,0,10);   // TopicID=1000
      CHECK(fa.push(buf,plen(10),o)==FeedAssembler::RC_BAD);
    }
    printf(fails? "FAILED %d\n":"ALL PASS\n",fails);
    return fails?1:0;
}
