#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"
#include "FramePacing.h"
#include <cydaw/base/DispatchPause.h>
#include <cydaw/base/EventLoop.h>
#include <cydaw/base/Thread.h>
#include <cyui/Core.h>
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace cydaw::v2 {
struct ImGuiHost::Native {
    GLFWwindow* window {};
    ImGuiContext* imgui {};
    bool ready {}, rendering {};
    float dpi {1};
    std::map<cydaw::base::Text, GLuint> textures;
};
ImGuiHost::ImGuiHost() : native_(std::make_unique<Native>()) {}
ImGuiHost::~ImGuiHost() {
    auto& n=*native_;
    if (!n.imgui) return;
    glfwMakeContextCurrent(n.window);
    ImGui::SetCurrentContext(n.imgui);
    for (const auto& item:n.textures) glDeleteTextures(1,&item.second);
    if(n.ready){ImGui_ImplOpenGL3_Shutdown();ImGui_ImplGlfw_Shutdown();}
    ImGui::DestroyContext(n.imgui);
}
void ImGuiHost::create(void* parent,int width,int height) {
    parent_=parent; bounds_={0,0,std::max(1,width),std::max(1,height)};createNativeWindow();
}
void ImGuiHost::createNativeWindow() {
    auto& n=*native_;
    n.window=static_cast<GLFWwindow*>(parent_);
    if(!n.window || n.ready)return;
    glfwMakeContextCurrent(n.window);glfwSwapInterval(0);
    IMGUI_CHECKVERSION();n.imgui=ImGui::CreateContext();ImGui::SetCurrentContext(n.imgui);
    auto& io=ImGui::GetIO();
    io.ConfigFlags|=ImGuiConfigFlags_NavEnableKeyboard;
    if(ownWindows)io.ConfigFlags|=ImGuiConfigFlags_DockingEnable;
    if(ownWindows && cydaw::base::SystemStats::getEnvironmentVariable("CYDAW_SINGLE_VIEWPORT",{}).isEmpty())
        io.ConfigFlags|=ImGuiConfigFlags_ViewportsEnable;
    io.ConfigViewportsNoTaskBarIcon=true;io.ConfigViewportsNoDefaultParent=false;
    io.ConfigWindowsMoveFromTitleBarOnly=true;io.ConfigDockingWithShift=false;
    io.ConfigDragClickToInputText=true;io.IniFilename=nullptr;
    float x=1,y=1;glfwGetWindowContentScale(n.window,&x,&y);n.dpi=std::max(.5f,x);
    theme::loadFonts();theme::apply(n.dpi);
    const auto wakeInput=[](GLFWwindow* window) {
        if(auto* host=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(window)))host->wake();
    };
    glfwSetWindowUserPointer(n.window,this);
    glfwSetKeyCallback(n.window,[](GLFWwindow* w,int,int,int,int){if(auto* h=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(w)))h->wake();});
    glfwSetMouseButtonCallback(n.window,[](GLFWwindow* w,int,int,int){if(auto* h=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(w)))h->wake();});
    glfwSetCursorPosCallback(n.window,[](GLFWwindow* w,double,double){if(auto* h=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(w)))h->wake();});
    glfwSetScrollCallback(n.window,[](GLFWwindow* w,double,double){if(auto* h=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(w)))h->wake();});
    glfwSetWindowRefreshCallback(n.window,wakeInput);
    glfwSetWindowContentScaleCallback(n.window,[](GLFWwindow* w,float x,float) {
        if(auto* h=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(w))){h->native_->dpi=std::max(.5f,x);h->wake();}
    });
    if(!ImGui_ImplGlfw_InitForOpenGL(n.window,true))return;
    if(!ImGui_ImplOpenGL3_Init("#version 330")){ImGui_ImplGlfw_Shutdown();return;}
    n.ready=true;
    glfwSetDropCallback(n.window,[](GLFWwindow* window,int count,const char** paths) {
        auto* host=static_cast<ImGuiHost*>(glfwGetWindowUserPointer(window));
        if(!host||!host->onFilesDropped)return;
        cydaw::base::TextList files;for(int i=0;i<count;++i)files.add(cydaw::base::Text::fromUTF8(paths[i]));
        double x=0,y=0;glfwGetCursorPos(window,&x,&y);host->onFilesDropped(files,float(x),float(y));
    });
    // MainWindow does not use this pointer; backend callbacks have their own context map.
    glfwSetWindowUserPointer(n.window,this);
    if(onInitialised)onInitialised();wake(30);
}
void ImGuiHost::setBounds(cydaw::base::Rectangle<int> bounds){bounds_=bounds;wake();}
void* ImGuiHost::nativeHandle() const noexcept {
    return native_->window?reinterpret_cast<void*>(static_cast<std::uintptr_t>(glfwGetX11Window(native_->window))):nullptr;
}
bool ImGuiHost::isReady()const noexcept{return native_->ready;}
float ImGuiHost::dpiScale()const noexcept{return native_->dpi;}
cydaw::base::Text ImGuiHost::rendererDescription()const {
    if(!native_->ready)return "OpenGL unavailable";
    glfwMakeContextCurrent(native_->window);
    const auto* renderer=glGetString(GL_RENDERER);
    return "OpenGL / "+cydaw::base::Text::fromUTF8(reinterpret_cast<const char*>(renderer?renderer:reinterpret_cast<const GLubyte*>("unknown")));
}
void ImGuiHost::wake(int frames){wakeFrames_=std::max(wakeFrames_,frames);}
void ImGuiHost::setAnimating(bool value){animating_=value;}
void ImGuiHost::setFrameRateLimit(int value)noexcept {frameRateHz_=value==30||value==120?value:60;nextFrameSeconds_=0;}
void ImGuiHost::poll(){vblank(cydaw::base::Time::getMillisecondCounterHiRes()*.001);}
void ImGuiHost::vblank(double now) {
    if(!native_->ready)return;
    if(!detail::frameDue(now,wakeFrames_<=0&&!animating_?12.:frameRateHz_,nextFrameSeconds_))return;
    if(wakeFrames_>0)--wakeFrames_;frame();
}
void ImGuiHost::captureNextFrame(const cydaw::base::File& file,std::function<void(bool)> done) {
    captureTarget_=file;captureDone_=std::move(done);wake();
}
void ImGuiHost::renderNow(){if(native_->ready)frame();}
unsigned long long ImGuiHost::texture(const cydaw::base::Text& key,const cydaw::base::Image& image) {
    auto& n=*native_;if(auto i=n.textures.find(key);i!=n.textures.end())return i->second;
    if(!n.ready||!image.isValid())return 0;
    glfwMakeContextCurrent(n.window);GLuint value=0;glGenTextures(1,&value);glBindTexture(GL_TEXTURE_2D,value);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,image.getWidth(),image.getHeight(),0,GL_RGBA,GL_UNSIGNED_BYTE,image.data());
    n.textures[key]=value;return value;
}
unsigned long long ImGuiHost::updateTexture(const cydaw::base::Text& key,const cydaw::base::Image& image) {
    if(!native_->ready||!image.isValid())return 0;
    auto i=native_->textures.find(key);if(i==native_->textures.end())return texture(key,image);
    glfwMakeContextCurrent(native_->window);glBindTexture(GL_TEXTURE_2D,i->second);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,image.getWidth(),image.getHeight(),0,GL_RGBA,GL_UNSIGNED_BYTE,image.data());
    return i->second;
}
void ImGuiHost::releaseTexture(const cydaw::base::Text& key) {
    if(auto i=native_->textures.find(key);i!=native_->textures.end()) {
        glfwMakeContextCurrent(native_->window);glDeleteTextures(1,&i->second);native_->textures.erase(i);
    }
}
void ImGuiHost::frame() {
    auto& n=*native_;if(n.rendering||cydaw::base::eventDispatchPaused())return;
    const cydaw::base::ScopedValueSetter<bool> rendering(n.rendering,true);
    glfwMakeContextCurrent(n.window);ImGui::SetCurrentContext(n.imgui);theme::useDpi(n.dpi);
    ImGui_ImplOpenGL3_NewFrame();ImGui_ImplGlfw_NewFrame();
    if(beforeNewFrame)beforeNewFrame();
    {
        const FrameCost::Scope measured(cost_);
        ImGui::NewFrame();cyui::setLocale(ui::language().toRawUTF8());
        if(onFrame)onFrame();cyui::renderNotifications();ImGui::Render();
    }
    int width=0,height=0;glfwGetFramebufferSize(n.window,&width,&height);
    glViewport(0,0,width,height);const auto bg=theme::vec(theme::palette().bg0);
    glClearColor(bg.x,bg.y,bg.z,1);glClear(GL_COLOR_BUFFER_BIT);ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    if(captureTarget_!=cydaw::base::File{}) {
        bool ok=false;
        if(width>0&&height>0) {
            std::vector<std::uint8_t> pixels(std::size_t(width)*std::size_t(height)*4);
            glPixelStorei(GL_PACK_ALIGNMENT,1);glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
            cydaw::base::Image image(width,height);
            for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
                const auto offset=(std::size_t(height-1-y)*width+x)*4;
                image.setPixelAt(x,y,cydaw::base::Colour(pixels[offset],pixels[offset+1],pixels[offset+2]));
            }
            captureTarget_.getParentDirectory().createDirectory();captureTarget_.deleteFile();
            cydaw::base::FileOutputStream stream(captureTarget_);ok=stream.openedOk()&&image.writePng(stream);
        }
        captureTarget_=cydaw::base::File{};if(auto done=std::exchange(captureDone_,{}))cydaw::base::EventLoop::post([done,ok]{done(ok);});
    }
    glfwSwapBuffers(n.window);
    if(ImGui::GetIO().ConfigFlags&ImGuiConfigFlags_ViewportsEnable) {
        auto* current=glfwGetCurrentContext();ImGui::UpdatePlatformWindows();ImGui::RenderPlatformWindowsDefault();glfwMakeContextCurrent(current);
        if(ImGui::GetPlatformIO().Viewports.Size>1)wake(2);
    }
}
} // namespace cydaw::v2
