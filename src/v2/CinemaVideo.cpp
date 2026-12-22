#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CinemaVideo.h"
#include "WorkerText.h"
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}
#include <cmath>
#include <mutex>
#include <vector>
namespace cydaw::v2 {
namespace {
cydaw::base::Text mediaError(const cydaw::base::Text& action,int code)
{
    char message[AV_ERROR_MAX_STRING_SIZE]{};av_strerror(code,message,sizeof(message));
    return action+" : "+cydaw::base::Text::fromUTF8(message);
}
// One demuxer and decoder per worker; FFmpeg never touches the audio device.
class MediaStream final {
public:
    AVFormatContext* format{};AVCodecContext* codec{};AVPacket* packet{};AVFrame* frame{};
    int index{-1},error{};bool draining{};double origin{},lastTime{};
    std::function<bool()> cancelled;
    ~MediaStream(){av_frame_free(&frame);av_packet_free(&packet);avcodec_free_context(&codec);avformat_close_input(&format);}
    cydaw::base::Result open(const cydaw::base::File& file,AVMediaType type,int threads,const std::function<bool()>& cancel)
    {
        cancelled=cancel;format=avformat_alloc_context();if(!format)return cydaw::base::Result::fail(ui::workerText("FFmpeg : mémoire insuffisante", "FFmpeg: not enough memory"));
        format->interrupt_callback={[](void* self){const auto& f=static_cast<MediaStream*>(self)->cancelled;return f&&f()?1:0;},this};
        auto result=avformat_open_input(&format,file.getFullPathName().toRawUTF8(),nullptr,nullptr);
        if(result<0)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, ouverture", "FFmpeg, opening"),result));
        result=avformat_find_stream_info(format,nullptr);
        if(result<0)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, analyse des pistes", "FFmpeg, reading the streams"),result));
        const AVCodec* decoder=nullptr;index=av_find_best_stream(format,type,-1,-1,&decoder,0);
        if(index==AVERROR_STREAM_NOT_FOUND)return cydaw::base::Result::ok();
        if(index<0)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, décodeur indisponible", "FFmpeg, no decoder"),index));
        codec=avcodec_alloc_context3(decoder);if(!codec)return cydaw::base::Result::fail(ui::workerText("FFmpeg : mémoire insuffisante", "FFmpeg: not enough memory"));
        result=avcodec_parameters_to_context(codec,format->streams[index]->codecpar);
        if(result<0)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, paramètres du codec", "FFmpeg, codec settings"),result));
        codec->thread_count=threads;
        result=avcodec_open2(codec,decoder,nullptr);
        if(result<0)return cydaw::base::Result::fail(mediaError(cydaw::base::Text("FFmpeg, codec"),result));
        packet=av_packet_alloc();frame=av_frame_alloc();
        if(!packet||!frame)return cydaw::base::Result::fail(ui::workerText("FFmpeg : mémoire insuffisante", "FFmpeg: not enough memory"));
        const auto* stream=format->streams[index];
        origin=stream->start_time!=AV_NOPTS_VALUE?stream->start_time*av_q2d(stream->time_base):
            format->start_time!=AV_NOPTS_VALUE?format->start_time/static_cast<double>(AV_TIME_BASE):0.0;
        return cydaw::base::Result::ok();
    }
    bool seek(double seconds)
    {
        const auto stamp=static_cast<std::int64_t>((seconds+origin)/av_q2d(format->streams[index]->time_base));
        error=av_seek_frame(format,index,stamp,AVSEEK_FLAG_BACKWARD);
        if(error<0)return false;
        avcodec_flush_buffers(codec);av_packet_unref(packet);av_frame_unref(frame);draining=false;lastTime=seconds;return true;
    }
    bool next()
    {
        av_frame_unref(frame);
        while(!cancelled||!cancelled()){
            error=avcodec_receive_frame(codec,frame);
            if(error>=0){
                const auto pts=frame->best_effort_timestamp;
                if(pts!=AV_NOPTS_VALUE)lastTime=pts*av_q2d(format->streams[index]->time_base)-origin;
                return true;
            }
            if(error==AVERROR_EOF)return false;
            if(error!=AVERROR(EAGAIN))return false;
            if(draining){error=AVERROR_EOF;return false;}
            for(;;){
                error=av_read_frame(format,packet);
                if(error<0){if(error!=AVERROR_EOF)return false;error=avcodec_send_packet(codec,nullptr);draining=true;break;}
                if(packet->stream_index==index){error=avcodec_send_packet(codec,packet);av_packet_unref(packet);break;}
                av_packet_unref(packet);
            }
            if(error<0&&error!=AVERROR_EOF)return false;
        }
        error=AVERROR_EXIT;return false;
    }
};
}
class CinemaVideo::Worker final:public cydaw::base::Thread {
public:
    explicit Worker(int width):Thread("CyDAW cinema video"),maximumWidth(width){startThread();}
    ~Worker()override{signalThreadShouldExit();notify();stopThread(10000);}
    const int maximumWidth;mutable std::mutex mutex;Snapshot state;cydaw::base::File requested;
    double requestedTime{};std::uint64_t sequence{};
    void request(const cydaw::base::File& f,double t){
        std::lock_guard guard(mutex);
        const auto fps=std::clamp(state.fps,1.0,240.0);
        t=std::floor(std::max(0.0,t)*fps+1.0e-8)/fps;
        if(f==requested&&std::abs(t-requestedTime)<.001)return;
        if(f!=requested){const auto revision=state.revision;state={};state.revision=revision;state.file=f.getFullPathName();state.loading=f!=cydaw::base::File();}
        requested=f;requestedTime=t;++sequence;notify();
    }
    void run()override{
        std::unique_ptr<MediaStream> reader;cydaw::base::File loaded;std::uint64_t handled=0;
        Snapshot metadata;double last=-1;SwsContext* scaler=nullptr;
        struct ScaleCleanup{SwsContext*& context;~ScaleCleanup(){sws_freeContext(context);}} cleanup{scaler};
        auto problem=[&](const cydaw::base::Text& error,std::uint64_t seq){std::lock_guard guard(mutex);if(seq==sequence){state.error=error;state.loading=false;++state.revision;}};
        while(!threadShouldExit()){
            cydaw::base::File file;double wanted;std::uint64_t seq;
            {std::lock_guard guard(mutex);file=requested;wanted=requestedTime;seq=sequence;}
            if(seq==handled){wait(20);continue;}handled=seq;
            if(file==cydaw::base::File()){reader.reset();loaded={};continue;}
            if(file!=loaded||!reader){
                reader=std::make_unique<MediaStream>();loaded={};metadata={};metadata.file=file.getFullPathName();
                const auto result=reader->open(file,AVMEDIA_TYPE_VIDEO,maximumWidth<=160?1:2,[this]{return threadShouldExit();});
                if(result.failed()){problem(result.getErrorMessage(),seq);reader.reset();continue;}
                if(reader->index<0){problem(ui::workerText("FFmpeg : aucune piste vidéo dans ce fichier", "FFmpeg: no video in this file"),seq);reader.reset();continue;}
                const auto* stream=reader->format->streams[reader->index];
                const auto rate=av_guess_frame_rate(reader->format,reader->format->streams[reader->index],nullptr);
                if(rate.num>0&&rate.den>0)metadata.fps=av_q2d(rate);
                metadata.codec=avcodec_get_name(reader->codec->codec_id);metadata.width=reader->codec->width;metadata.height=reader->codec->height;
                metadata.duration=stream->duration!=AV_NOPTS_VALUE?stream->duration*av_q2d(stream->time_base):
                    reader->format->duration!=AV_NOPTS_VALUE?reader->format->duration/static_cast<double>(AV_TIME_BASE):0;
                if(metadata.width<=0||metadata.height<=0||metadata.width>16384||metadata.height>16384){problem(ui::workerText("FFmpeg : dimensions vidéo non prises en charge", "FFmpeg: unsupported picture size"),seq);reader.reset();continue;}
                loaded=file;last=-1;
            }
            wanted=metadata.duration>0?std::clamp(wanted,0.0,std::max(0.0,metadata.duration-1/metadata.fps)):std::max(0.0,wanted);
            if(last<0||wanted<last-.25/metadata.fps||wanted>last+.5){
                if(!reader->seek(wanted)){problem(mediaError(ui::workerText("FFmpeg, déplacement vidéo", "FFmpeg, seeking"),reader->error),seq);continue;}last=-1;
            }
            AVFrame* selected=av_frame_alloc();if(!selected){problem(ui::workerText("FFmpeg : mémoire insuffisante", "FFmpeg: not enough memory"),seq);continue;}
            bool obsolete=false;
            while(reader->next()){
                av_frame_unref(selected);av_frame_ref(selected,reader->frame);last=reader->lastTime;
                if(last+.5/metadata.fps>=wanted)break;
                {std::lock_guard guard(mutex);if(sequence!=seq){obsolete=true;break;}}
            }
            if(obsolete||threadShouldExit()||!selected->data[0]){av_frame_free(&selected);continue;}
            if(reader->error<0&&reader->error!=AVERROR_EOF){problem(mediaError(ui::workerText("FFmpeg, décodage vidéo", "FFmpeg, video decoding"),reader->error),seq);av_frame_free(&selected);continue;}
            const auto factor=std::min(1.0,static_cast<double>(maximumWidth)/std::max(static_cast<double>(selected->width),selected->height*16.0/9));
            const auto outW=std::max(1,static_cast<int>(selected->width*factor)),outH=std::max(1,static_cast<int>(selected->height*factor));
            scaler=sws_getCachedContext(scaler,selected->width,selected->height,static_cast<AVPixelFormat>(selected->format),outW,outH,AV_PIX_FMT_RGBA,SWS_BILINEAR,nullptr,nullptr,nullptr);
            if(!scaler){problem(ui::workerText("FFmpeg : conversion de l'image impossible", "FFmpeg: the picture cannot be converted"),seq);av_frame_free(&selected);continue;}
            cydaw::base::Image image(outW,outH);
            {std::uint8_t* planes[]={image.writableData(),nullptr,nullptr,nullptr};int strides[]={image.stride(),0,0,0};
                sws_scale(scaler,selected->data,selected->linesize,0,selected->height,planes,strides);
            }
            av_frame_free(&selected);
            {std::lock_guard guard(mutex);if(sequence==seq){const auto revision=state.revision+1;state=metadata;state.image=image;state.time=last;state.loading=false;state.revision=revision;}}
        }
    }
};
CinemaVideo::CinemaVideo(int width):worker_(std::make_unique<Worker>(std::clamp(width,80,1920))){}
CinemaVideo::~CinemaVideo()=default;
void CinemaVideo::request(const cydaw::base::File& file,double seconds){worker_->request(file,seconds);}
CinemaVideo::Snapshot CinemaVideo::snapshot()const{std::lock_guard guard(worker_->mutex);return worker_->state;}

cydaw::base::Result CinemaVideo::extractAudio(const cydaw::base::File& source,const cydaw::base::File& wav,const std::function<bool()>& cancel,bool* hasAudio)
{
    if(hasAudio)*hasAudio=false;
    MediaStream input;const auto opened=input.open(source,AVMEDIA_TYPE_AUDIO,2,cancel);
    if(opened.failed())return opened;
    if(input.index<0)return cydaw::base::Result::ok();
    if(hasAudio)*hasAudio=true;
    cydaw::base::FileOutputStream out(wav);if(out.failedToOpen())return out.getStatus();
    out.write("RIFF",4);out.writeInt(0);out.write("WAVEfmt ",8);out.writeInt(16);out.writeShort(1);out.writeShort(2);
    out.writeInt(48000);out.writeInt(192000);out.writeShort(4);out.writeShort(16);out.write("data",4);out.writeInt(0);
    SwrContext* converter=nullptr;AVChannelLayout sourceLayout{};
    struct Cleanup{SwrContext*& context;AVChannelLayout& layout;~Cleanup(){swr_free(&context);av_channel_layout_uninit(&layout);}} cleanup{converter,sourceLayout};
    int sourceRate=0,sourceFormat=-1;std::uint64_t bytes=0;std::vector<std::uint8_t> pcm;
    auto write=[&](int count)->cydaw::base::Result{
        if(count<0)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, conversion audio", "FFmpeg, audio conversion"),count));
        const auto size=static_cast<std::size_t>(count)*4;
        if(bytes+size>0xffffff00u)return cydaw::base::Result::fail(ui::workerText("Bande son trop longue pour un WAV PCM classique", "Soundtrack too long for a plain PCM WAV"));
        if(!out.write(pcm.data(),size))return out.getStatus();bytes+=size;return cydaw::base::Result::ok();
    };
    // What the resampler still holds, written out (at the end, and before the
    // stream changes its layout, format or rate).
    auto drain=[&]()->cydaw::base::Result{
        if(converter)for(;;){
            pcm.resize(4096*4);std::uint8_t* output[]={pcm.data()};const auto count=swr_convert(converter,output,4096,nullptr,0);
            if(!count)break;const auto written=write(count);if(written.failed())return written;
        }
        return cydaw::base::Result::ok();
    };
    while(input.next()){
        auto* frame=input.frame;
        // A stream may change mid-way (a broadcast going from 5.1 to stereo):
        // the resampler is made again for the new frames, never fed planes it
        // does not expect.
        if(converter&&(frame->sample_rate!=sourceRate||frame->format!=sourceFormat||av_channel_layout_compare(&frame->ch_layout,&sourceLayout)!=0)){
            const auto drained=drain();if(drained.failed())return drained;
            swr_free(&converter);
        }
        if(!converter){
            AVChannelLayout stereo=AV_CHANNEL_LAYOUT_STEREO;
            if(frame->sample_rate<=0||frame->ch_layout.nb_channels<=0)continue;
            sourceRate=frame->sample_rate;sourceFormat=frame->format;
            av_channel_layout_uninit(&sourceLayout);
            if(av_channel_layout_copy(&sourceLayout,&frame->ch_layout)<0)return cydaw::base::Result::fail(ui::workerText("FFmpeg, préparation audio", "FFmpeg, audio set-up"));
            auto result=swr_alloc_set_opts2(&converter,&stereo,AV_SAMPLE_FMT_S16,48000,&frame->ch_layout,static_cast<AVSampleFormat>(frame->format),sourceRate,0,nullptr);
            if(result>=0)result=swr_init(converter);
            if(result<0)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, préparation audio", "FFmpeg, audio set-up"),result));
        }
        const auto count=static_cast<int>(av_rescale_rnd(swr_get_delay(converter,sourceRate)+frame->nb_samples,48000,sourceRate,AV_ROUND_UP));
        pcm.resize(static_cast<std::size_t>(count)*4);std::uint8_t* output[]={pcm.data()};
        const auto written=write(swr_convert(converter,output,count,const_cast<const std::uint8_t**>(frame->extended_data),frame->nb_samples));
        if(written.failed())return written;
    }
    if(cancel&&cancel())return cydaw::base::Result::fail(ui::workerText("Import audio annulé", "Audio import cancelled"));
    if(input.error!=AVERROR_EOF)return cydaw::base::Result::fail(mediaError(ui::workerText("FFmpeg, décodage audio", "FFmpeg, audio decoding"),input.error));
    if(const auto drained=drain();drained.failed())return drained;
    if(!bytes)return cydaw::base::Result::fail(ui::workerText("Bande son vide", "Empty soundtrack"));
    out.setPosition(4);out.writeInt(static_cast<int>(bytes+36));out.setPosition(40);out.writeInt(static_cast<int>(bytes));out.flush();
    return out.getStatus();
}
}
