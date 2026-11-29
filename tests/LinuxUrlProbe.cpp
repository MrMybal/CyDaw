#include <cydaw/base/Url.h>
#include <cydaw/base/Value.h>
#include <iostream>
using namespace cydaw::base;
int main(int argc,char** argv) {
    if(argc!=2)return 2;
    int status{};TextMap headers;
    auto stream=Url(Text::fromUTF8(argv[1])).createInputStream(Url::InputStreamOptions(Url::ParameterHandling::inAddress)
        .withStatusCode(&status).withResponseHeaders(&headers).withConnectionTimeoutMs(2000));
    if(!stream){std::cerr<<"No HTTP stream\n";return 1;}
    std::uint64_t count{};bool valid=true;char buffer[8191];
    while(!stream->isExhausted()) {
        const auto n=stream->read(buffer,sizeof(buffer));if(n<=0)break;
        for(int i=0;i<n;++i)valid=valid&&static_cast<unsigned char>(buffer[i])==((count+i)%251);
        count+=n;
    }
    auto* result=new Object();result->setProperty("status",status);result->setProperty("bytes",int64(count));
    result->setProperty("valid",valid);result->setProperty("header",headers.getValue("X-Cydaw-QA",{}));
    std::cout<<JSON::toString(Value(result),false)<<'\n';return valid?0:1;
}
