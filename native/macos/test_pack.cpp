// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstdint>
int main() {
    int16_t input[2*8192];
    uint64_t la[8192];
    while(auto n=fread(input,4,8192,stdin)) {
        for(size_t i=0;i<n;++i) {
            uint32_t i12=(static_cast<uint16_t>(input[2*i])>>4);
            uint32_t q12=(static_cast<uint16_t>(input[2*i+1])>>4);
            la[i]=i12|(q12<<12);
        }
        if(fwrite(la,8,n,stdout)!=n)return 1;
    }
    return ferror(stdin)?2:0;
}
