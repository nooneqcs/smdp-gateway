#pragma once
#include <cstdint>
#include <cstring>
#include <climits>
#include "mirp.h"

namespace smdp {

struct FeedStats {
    uint64_t pkts_in=0, delivered=0, msg_end=0, dup=0;
    uint64_t buffered=0, gap_events=0, lost=0;
    uint64_t heartbeat=0, center_changes=0, bad=0, other_type=0;
};

class FeedAssembler {
public:
    enum Rc { RC_OK=0, RC_BUFFERED, RC_DUP, RC_HEARTBEAT, RC_CENTER, RC_BAD, RC_NOMEM };
    static constexpr int WIN = 64;
    static constexpr uint32_t MAXPKT = 1232;

    void set_topic(int16_t t){ topic_=t; }
    void reset(){ next_=-1; in_msg_=false; for(int i=0;i<WIN;i++) win_[i].used=false; }
    const FeedStats& stats() const { return st_; }
    int64_t next_pktno() const { return next_; }

    template <class Emit>
    int push(const uint8_t* mirp, uint32_t n, Emit&& emit){
        MirpHeader h;
        if(ParseMirpHeader(mirp,n,h)!=0){ st_.pkts_in++; st_.bad++; return RC_BAD; }
        return push_parsed(h,mirp,n,emit);
    }

    // 调用方已解析报文头时使用：省掉一次 ParseMirpHeader
    template <class Emit>
    int push_parsed(const MirpHeader& h, const uint8_t* mirp, uint32_t n, Emit&& emit){
        st_.pkts_in++;
        if(topic_>=0 && h.TopicID!=topic_){ st_.bad++; return RC_BAD; }
        if(h.TypeID==0x00){ st_.heartbeat++; return RC_HEARTBEAT; }
        if(h.TypeID!=0x01){ st_.other_type++; return RC_BAD; }
        if(n>MAXPKT || n<sizeof(MirpHeader)+h.Length){ st_.bad++; return RC_BAD; }

        if(!have_center_){ have_center_=true; center_=h.CenterChangeNo; }
        else if(center_!=h.CenterChangeNo){
            center_=h.CenterChangeNo; reset(); st_.center_changes++;
            return RC_CENTER;
        }

        const int64_t no=h.PacketNo;
        if(next_<0) next_=no;
        if(no<next_){ st_.dup++; return RC_DUP; }

        if(no==next_){                                    // 顺序到达：零拷贝直接放行
            const bool end=((h.Flag&0x10)==0);
            emit(mirp,n,end,no);
            st_.delivered++;
            if(end){ st_.msg_end++; in_msg_=false; } else in_msg_=true;
            next_=no+1;
            drain(emit);
            return RC_OK;
        }

        if(find(no)>=0){ st_.dup++; return RC_DUP; }
        if(no-next_>(int64_t)WIN) gap(next_,no);

        int k=find_free();
        if(k<0){
            int64_t mn=min_buffered();
            if(mn==INT64_MAX) return RC_NOMEM;
            gap(next_,mn); drain(emit); k=find_free();
            if(k<0) return RC_NOMEM;
        }
        Slot& s=win_[k];
        s.used=true; s.no=no; s.flag=h.Flag; s.len=n; ++pending_;
        std::memcpy(s.store,mirp,n);   // 拷贝，避免悬垂
        st_.buffered++;
        drain(emit);
        return RC_BUFFERED;
    }

private:
    struct Slot{ bool used=false; int64_t no=0; uint8_t flag=0; uint32_t len=0; uint8_t store[MAXPKT]; };
    Slot win_[WIN];
    int64_t next_=-1;
    int16_t topic_=-1;
    int16_t center_=-1000;
    bool have_center_=false, in_msg_=false;
    int pending_=0;
    FeedStats st_;

    int find(int64_t no) const { for(int i=0;i<WIN;i++) if(win_[i].used&&win_[i].no==no) return i; return -1; }
    int find_free() const { for(int i=0;i<WIN;i++) if(!win_[i].used) return i; return -1; }
    int64_t min_buffered() const { int64_t m=INT64_MAX; for(int i=0;i<WIN;i++) if(win_[i].used&&win_[i].no<m) m=win_[i].no; return m; }
    void purge_below(int64_t no){ for(int i=0;i<WIN;i++) if(win_[i].used&&win_[i].no<no){ win_[i].used=false; --pending_; } }
    void gap(int64_t from,int64_t to){ if(to>from){ st_.lost+=(uint64_t)(to-from); st_.gap_events++; } next_=to; purge_below(to); }

    template <class Emit>
    void drain(Emit& emit){
        if(pending_<=0) return;
        for(;;){
            int k=find(next_);
            if(k<0) break;
            Slot& s=win_[k];
            const bool end=((s.flag&0x10)==0);
            emit(s.store,s.len,end,s.no);
            st_.delivered++;
            if(end){ st_.msg_end++; in_msg_=false; } else in_msg_=true;
            s.used=false; --pending_;
            next_=s.no+1;
        }
    }
};

} // namespace smdp
