#include "nv12_convert.h"
__device__ int yy(uchar4 c){return 16+(47*c.x+157*c.y+16*c.z+128)/256;}
__global__ void convert(cudaSurfaceObject_t s,unsigned char* p,size_t pitch,int w,int h){
 int x=(blockIdx.x*blockDim.x+threadIdx.x)*2,y=(blockIdx.y*blockDim.y+threadIdx.y)*2;
 if(x>=w||y>=h)return;
 int r=0,g=0,b=0;
 for(int j=0;j<2;j++)for(int i=0;i<2;i++){uchar4 c=surf2Dread<uchar4>(s,(x+i)*4,y+j);p[(y+j)*pitch+x+i]=yy(c);r+=c.x;g+=c.y;b+=c.z;}
 auto uv=p+pitch*h+(y/2)*pitch+x;
 uv[0]=(131072-26*r-87*g+113*b+512)/1024;
 uv[1]=(131072+113*r-103*g-10*b+512)/1024;
}
cudaError_t convertNV12(cudaSurfaceObject_t s,unsigned char* p,size_t pitch,int w,int h,cudaStream_t stream){convert<<<dim3((w+31)/32,(h+15)/16),dim3(16,8),0,stream>>>(s,p,pitch,w,h);return cudaGetLastError();}
