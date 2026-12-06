/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Probe (not shipped): walk a real .one transaction log and find which CRC-32
 * variant and coverage reproduce the stored sentinel CRCs, so the revision
 * writer can emit a CRC the file's own history validates. Libc harness. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t rd32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
static uint64_t rd64(const uint8_t *p){return (uint64_t)rd32(p)|((uint64_t)rd32(p+4)<<32);}

/* standard zlib/PNG CRC-32 (reflected, poly 0xEDB88320, init ~0, final ~) */
static uint32_t crc32z(const uint8_t *buf,size_t n)
{
    uint32_t crc=0xFFFFFFFFu; size_t i; int b;
    for(i=0;i<n;i++){ crc ^= buf[i];
        for(b=0;b<8;b++) crc = (crc&1) ? (crc>>1)^0xEDB88320u : (crc>>1); }
    return crc^0xFFFFFFFFu;
}

int main(int argc,char**argv)
{
    FILE*f; long len; uint8_t*d; size_t i;
    uint32_t ctx; uint64_t tstp; uint32_t tcb;
    if(argc!=2){fprintf(stderr,"usage: %s file.one\n",argv[0]);return 2;}
    f=fopen(argv[1],"rb"); if(!f){perror("open");return 2;}
    fseek(f,0,SEEK_END);len=ftell(f);fseek(f,0,SEEK_SET);
    d=malloc(len); if(fread(d,1,len,f)!=(size_t)len){return 2;} fclose(f);

    ctx = rd32(d+0x60);
    tstp= rd64(d+0xA0); tcb=rd32(d+0xA8);
    printf("cTransactionsInLog=%u  fcrTransactionLog stp=%llu cb=%u  fileLen=%ld\n",
           ctx,(unsigned long long)tstp,tcb,len);
    printf("cbExpectedFileLength=%llu\n",(unsigned long long)rd64(d+0xC4));
    if(tstp==0||tstp==UINT64_MAX||tstp+tcb>(uint64_t)len){printf("no transaction log\n");return 1;}

    /* collect the 8-byte entries of the FIRST fragment (region = cb - 12 for
     * nextFragment; real files pad to an 8-byte boundary, so stop at srcID==0
     * or region end). Split into transactions at each sentinel (srcID==1). */
    {
        size_t region_end = (size_t)tstp + tcb - 12;    /* before nextFragment */
        size_t p = (size_t)tstp, txstart = (size_t)tstp;
        size_t prev_sentinel_end = (size_t)tstp;
        size_t logstart = (size_t)tstp;
        int txn = 0;
        printf("\n-- zlib CRC-32, candidate running coverages --\n");
        while(p + 8 <= region_end){
            uint32_t src=rd32(d+p), sw=rd32(d+p+4);
            if(src==0) break;                 /* padding */
            if(src==1){
                uint32_t stored=sw;
                /* coverage candidates, all zlib CRC-32:
                 *  a) running [logstart .. sentinel)         all prior bytes, excl this sentinel
                 *  b) running [logstart .. sentinel+4)       incl this sentinel's srcID
                 *  c) reset   [txstart .. sentinel)          this txn's entries, excl sentinel
                 *  d) reset   [prevSentinelEnd .. sentinel)  since prev sentinel end
                 *  e) reset   [txstart .. sentinel+4)        this txn incl srcID        */
                const char*hit="(none)";
                if      (crc32z(d+logstart, p-logstart)==stored)                 hit="a: running [log..sentinel)";
                else if (crc32z(d+logstart, p+4-logstart)==stored)               hit="b: running [log..sentinel+4)";
                else if (crc32z(d+txstart, p-txstart)==stored)                   hit="c: reset [txstart..sentinel)";
                else if (crc32z(d+prev_sentinel_end, p-prev_sentinel_end)==stored)hit="d: reset [prevEnd..sentinel)";
                else if (crc32z(d+txstart, p+4-txstart)==stored)                 hit="e: reset [txstart..sentinel+4)";
                printf("txn %-2d sentinel@%zu stored=0x%08X  -> %s\n",txn,p,stored,hit);
                txn++; txstart=p+8; prev_sentinel_end=p+8;
            }
            p+=8;
        }
        printf("\nfound %d transactions in first fragment (header says %u total)\n",txn,ctx);
    }
    (void)i;
    free(d);
    return 0;
}
