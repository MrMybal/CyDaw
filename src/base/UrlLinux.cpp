#include <cydaw/base/Url.h>
#include <curl/curl.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace cydaw::base {
namespace {
// libcurl's multi API keeps reads incremental. A paused transfer holds at most
// one bounded block, rather than buffering an entire sound bank in memory.
class CurlInputStream final : public InputStream {
  CURL* request_{};
  CURLM* multi_{};
  curl_slist* extra_{};
  std::vector<char> buffer_;
  std::size_t offset_{};
  int64 position_{}, length_{-1};
  bool done_{}, paused_{}, failed_{};
  TextMap headers_;
  static std::size_t body(char* data,std::size_t size,std::size_t count,void* context) {
    auto& self=*static_cast<CurlInputStream*>(context);const auto bytes=size*count;
    if(self.buffer_.size()+bytes>256*1024){self.paused_=true;return CURL_WRITEFUNC_PAUSE;}
    self.buffer_.insert(self.buffer_.end(),data,data+bytes);return bytes;
  }
  static std::size_t header(char* data,std::size_t size,std::size_t count,void* context) {
    auto& self=*static_cast<CurlInputStream*>(context);const auto bytes=size*count;
    const auto line=Text::fromUTF8(data,int(bytes)).trim();
    if(line.startsWith("HTTP/"))self.headers_=TextMap{};
    else if(const auto colon=line.indexOfChar(':');colon>0)
      self.headers_.set(line.substring(0,colon).trim(),line.substring(colon+1).trim());
    return bytes;
  }
  void pump() {
    int running{};
    if(curl_multi_perform(multi_,&running)!=CURLM_OK){failed_=done_=true;return;}
    int queued{};
    while(auto* message=curl_multi_info_read(multi_,&queued))
      if(message->msg==CURLMSG_DONE){done_=true;failed_=message->data.result!=CURLE_OK;}
    if(!done_&&buffer_.empty())curl_multi_poll(multi_,nullptr,0,100,nullptr);
  }
public:
  ~CurlInputStream() override {
    if(multi_&&request_)curl_multi_remove_handle(multi_,request_);
    if(request_)curl_easy_cleanup(request_);
    if(multi_)curl_multi_cleanup(multi_);
    if(extra_)curl_slist_free_all(extra_);
  }
  bool open(const Text& address,const Url::InputStreamOptions& options) {
    static const auto initialised=curl_global_init(CURL_GLOBAL_DEFAULT);
    if(initialised!=CURLE_OK)return false;
    request_=curl_easy_init();multi_=curl_multi_init();if(!request_||!multi_)return false;
    curl_easy_setopt(request_,CURLOPT_URL,address.toRawUTF8());
    curl_easy_setopt(request_,CURLOPT_PROTOCOLS_STR,"http,https");
    // Never from a secure address to one in clear (WinHTTP's own rule).
    curl_easy_setopt(request_,CURLOPT_REDIR_PROTOCOLS_STR,
                     address.startsWithIgnoreCase("https://")?"https":"http,https");
    curl_easy_setopt(request_,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(request_,CURLOPT_CONNECTTIMEOUT_MS,long(std::max(1,options.timeout)));
    curl_easy_setopt(request_,CURLOPT_LOW_SPEED_LIMIT,1L);
    curl_easy_setopt(request_,CURLOPT_LOW_SPEED_TIME,long(std::max(1,options.timeout/1000)));
    curl_easy_setopt(request_,CURLOPT_FOLLOWLOCATION,options.redirects>0?1L:0L);
    curl_easy_setopt(request_,CURLOPT_MAXREDIRS,long(std::max(0,options.redirects)));
    curl_easy_setopt(request_,CURLOPT_USERAGENT,"CyDaw/1.0");
    curl_easy_setopt(request_,CURLOPT_WRITEFUNCTION,body);curl_easy_setopt(request_,CURLOPT_WRITEDATA,this);
    curl_easy_setopt(request_,CURLOPT_HEADERFUNCTION,header);curl_easy_setopt(request_,CURLOPT_HEADERDATA,this);
    for(const auto& line:TextList::fromLines(options.extra))
      if(line.trim().isNotEmpty())extra_=curl_slist_append(extra_,line.toRawUTF8());
    if(extra_)curl_easy_setopt(request_,CURLOPT_HTTPHEADER,extra_);
    if(curl_multi_add_handle(multi_,request_)!=CURLM_OK)return false;
    while(buffer_.empty()&&!done_)pump();
    long status{};curl_easy_getinfo(request_,CURLINFO_RESPONSE_CODE,&status);
    curl_off_t length{-1};curl_easy_getinfo(request_,CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,&length);length_=length;
    if(options.status)*options.status=int(status);
    if(options.headers)*options.headers=headers_;
    return !failed_;
  }
  int read(void* target,int maximum) override {
    if(!target||maximum<=0)return 0;
    if(offset_==buffer_.size()) {
      buffer_.clear();offset_=0;
      if(paused_){paused_=false;curl_easy_pause(request_,CURLPAUSE_CONT);}
      while(buffer_.empty()&&!done_)pump();
    }
    const auto count=std::min<std::size_t>(maximum,buffer_.size()-offset_);
    if(count)std::memcpy(target,buffer_.data()+offset_,count);
    offset_+=count;position_+=int64(count);return int(count);
  }
  int64 getPosition() override{return position_;}
  int64 getTotalLength() override{return length_;}
  bool setPosition(int64 value) override{return value==position_;}
  bool isExhausted() override{return done_&&offset_==buffer_.size();}
};
}
std::unique_ptr<InputStream> Url::createInputStream(const InputStreamOptions& options) const {
  auto stream=std::make_unique<CurlInputStream>();
  return stream->open(value_,options)?std::move(stream):nullptr;
}
} // namespace cydaw::base
