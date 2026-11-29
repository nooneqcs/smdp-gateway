#include <cstdio>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <cstdlib>
#include <x86intrin.h>
static double tsc_ghz(){
    timespec a,b,t; clock_gettime(CLOCK_MONOTONIC,&a); uint64_t c0=__rdtsc();
    clock_gettime(CLOCK_MONOTONIC,&t); double end=(double)t.tv_sec+t.tv_nsec/1e9+0.15;
    volatile uint64_t x=0;
    for(;;){ clock_gettime(CLOCK_MONOTONIC,&t); if((double)t.tv_sec+t.tv_nsec/1e9>=end)break; x+=1; }
    uint64_t c1=__rdtsc(); clock_gettime(CLOCK_MONOTONIC,&b);
    double sec=(double)(b.tv_sec-a.tv_sec)+(b.tv_nsec-a.tv_nsec)/1e9;
    return (double)(c1-c0)/sec/1e9;
}
int main(){
    double ghz=tsc_ghz(); double k=1.0/ghz;
    volatile uint64_t s=0; uint64_t a=__rdtsc();
    for(uint64_t i=0;i<100000000ULL;i++) s+=(i*2654435761u)^(s>>3);
    uint64_t b=__rdtsc();
    size_t N=4u<<20; uint8_t* arr=(uint8_t*)aligned_alloc(64,N); memset(arr,1,N);
    volatile uint64_t acc=0; uint64_t c=__rdtsc();
    for(int r=0;r<200;r++){ for(size_t j=0;j<N;j+=64) acc+=arr[j]; }
    uint64_t d=__rdtsc();
    size_t M=1u<<20; uint32_t* idx=(uint32_t*)aligned_alloc(64,M*4);
    for(size_t j=0;j<M;j++) idx[j]=(uint32_t)((j*2654435761u)&(M-1));
    volatile uint32_t p2=0; uint64_t e=__rdtsc();
    for(int r=0;r<2000000;r++){ p2=idx[p2&(M-1)]; }
    uint64_t f=__rdtsc();
    printf("%llu %llu %llu\n",(unsigned long long)((b-a)*k),(unsigned long long)((d-c)*k),(unsigned long long)((f-e)*k));
    return (int)((s+acc+p2)&0);
}
