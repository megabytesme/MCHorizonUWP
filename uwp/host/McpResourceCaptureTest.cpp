// Actual App.cpp resolver/capture bodies, with controlled read-only providers.
// No Windows storage, package activation, preparation or engine is executed.
#include "McpResourceCapture.h"
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
namespace Platform {
struct FailureException {};
struct String {
    std::wstring value;
    explicit String(const wchar_t* text):value(text){}
    explicit String(std::wstring text):value(std::move(text)){}
    const wchar_t* Data()const{return value.data();}
    unsigned Length()const{return static_cast<unsigned>(value.size());}
    static std::shared_ptr<String> Concat(const std::shared_ptr<String>& a,const std::shared_ptr<String>& b) {
        return std::make_shared<String>(a->value+b->value);
    }
};
}
using Text=std::shared_ptr<Platform::String>;
static Text text(const wchar_t* value){return std::make_shared<Platform::String>(value);}
struct Folder {Text Path;};
struct Identity {Text Name,Publisher;};
struct Dependency {std::shared_ptr<Identity> Id;std::shared_ptr<Folder> InstalledLocation;};
struct Dependencies {
    unsigned Size=0,reads=0;int fail_index=-1;bool grow=false;
    std::vector<std::shared_ptr<Dependency>> values;
    std::shared_ptr<Dependency> GetAt(unsigned index){
        ++reads;if(fail_index==static_cast<int>(index))throw Platform::FailureException();
        if(grow)++Size;return values.at(index%values.size());
    }
};
namespace Windows {namespace ApplicationModel {
struct Package;
struct CurrentPackage {
    std::shared_ptr<Package> value;bool fail=false;unsigned reads=0;
    Package* operator->(){++reads;if(fail)throw Platform::FailureException();return value.get();}
};
struct Package {
    static CurrentPackage Current;
    std::shared_ptr<Folder> InstalledLocation;
    std::shared_ptr<::Dependencies> Dependencies;
    std::shared_ptr<Identity> Id;
};
CurrentPackage Package::Current;
}namespace Storage {
struct ApplicationData {static std::shared_ptr<ApplicationData> Current;std::shared_ptr<Folder> LocalFolder;};
std::shared_ptr<ApplicationData> ApplicationData::Current;
}}
using DWORD=unsigned;using HANDLE=intptr_t;
constexpr HANDLE INVALID_HANDLE_VALUE=-1;
constexpr DWORD GENERIC_READ=1,FILE_SHARE_READ=2,FILE_SHARE_WRITE=4,FILE_SHARE_DELETE=8,OPEN_EXISTING=16;
static std::atomic<DWORD> current_window_thread{1};
static thread_local DWORD thread_id=9;
static DWORD GetCurrentThreadId(){return thread_id;}
static HANDLE open_result=INVALID_HANDLE_VALUE;
static DWORD open_error=2,reported_error=0;
static unsigned opens=0,closes=0;
static std::wstring opened;
static HANDLE CreateFile2(const wchar_t* path,DWORD access,DWORD sharing,DWORD mode,void* options){
    assert(access==GENERIC_READ && sharing==(FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE));
    assert(mode==OPEN_EXISTING && !options);++opens;opened=path;
    reported_error=open_result==INVALID_HANDLE_VALUE ? open_error : 0;return open_result;
}
static void CloseHandle(HANDLE value){assert(value==77);++closes;}

#include "ResourceCaptureSource.inc"

using namespace horizon_uwp::resource_capture;
static unsigned scenarios=0;
static void reset(){
    thread_id=9;current_window_thread=1;opens=closes=0;opened.clear();open_result=INVALID_HANDLE_VALUE;open_error=2;reported_error=0;
    auto package=std::make_shared<Windows::ApplicationModel::Package>();
    package->InstalledLocation=std::make_shared<Folder>(Folder{text(L"package")});
    package->Id=std::make_shared<Identity>(Identity{text(L"Horizon.App"),text(L"publisher")});
    package->Dependencies=std::make_shared<Dependencies>();
    Windows::ApplicationModel::Package::Current={package,false,0};
    auto app=std::make_shared<Windows::Storage::ApplicationData>();
    app->LocalFolder=std::make_shared<Folder>(Folder{text(L"local")});
    Windows::Storage::ApplicationData::Current=app;
}
static void add(const wchar_t* name,const wchar_t* publisher,const wchar_t* path){
    auto d=std::make_shared<Dependency>();d->Id=std::make_shared<Identity>(Identity{text(name),text(publisher)});
    d->InstalledLocation=std::make_shared<Folder>(Folder{text(path)});
    auto deps=Windows::ApplicationModel::Package::Current.value->Dependencies;
    deps->values.push_back(d);deps->Size=static_cast<unsigned>(deps->values.size());
}
static Result capture(std::function<bool(const Roots&)> action){
    return capture_resource_roots(&action,[](void* ctx,const Roots& roots){return (*static_cast<decltype(action)*>(ctx))(roots);});
}
static void selected(const wchar_t* expected){
    auto local=Windows::Storage::ApplicationData::Current->LocalFolder->Path;
    const auto legacy=legacy_resolve_resources(local);
    const auto launch=resolve_resources(local);
    assert(legacy->value==expected && launch->value==legacy->value);
    unsigned calls=0;
    assert(capture([&](const Roots& roots){++calls;assert(roots.resources==launch->value);assert(roots.game==L"local\\game");return true;})==Result::Captured);
    assert(calls==1);++scenarios;
}
static void unavailable(){unsigned calls=0;assert(capture([&](const Roots&){++calls;return true;})==Result::Unavailable);assert(!calls);++scenarios;}
int main(){
    reset();open_result=77;Windows::ApplicationModel::Package::Current.fail=true;
    selected(L"local\\resources");assert(opens==3 && closes==3);
    reset();selected(L"package\\resources");assert(!closes && reported_error==2);
    reset();add(L"Horizon.Asset.One",L"publisher",L"asset");selected(L"asset\\resources");
    reset();add(L"Horizon.Asset.Other",L"foreign",L"wrong");add(L"Other.Asset.One",L"publisher",L"wrong");
    add(L"Horizon.Asset.One",L"publisher",L"right");selected(L"right\\resources");
    reset();add(L"horizon.Asset.One",L"publisher",L"wrong");selected(L"package\\resources");
    reset();add(L"Horizon.Asset.One",L"Publisher",L"wrong");selected(L"package\\resources");
    reset();add(L"Horizon.Asset.One",L"publisher",L"one");add(L"Horizon.Asset.Two",L"publisher",L"two");
    unavailable();bool legacy_failed=false;try{legacy_resolve_resources(text(L"local"));}catch(...){legacy_failed=true;}assert(legacy_failed);
    // Both missing and access-denied local probes have the resolver's same
    // INVALID_HANDLE_VALUE semantics: inspect selected fallback, never infer missing.
    reset();open_error=5;selected(L"package\\resources");assert(reported_error==5);
    reset();Windows::ApplicationModel::Package::Current.fail=true;unavailable();
    reset();add(L"Other.One",L"publisher",L"unused");Windows::ApplicationModel::Package::Current.value->Dependencies->fail_index=0;unavailable();
    reset();current_window_thread=0;unavailable();assert(!opens);
    reset();thread_id=1;unavailable();assert(!opens);
    reset();assert(capture_resource_roots(nullptr,nullptr)==Result::Unavailable);assert(!opens);++scenarios;
    reset();Windows::Storage::ApplicationData::Current->LocalFolder->Path=nullptr;unavailable();assert(!opens);
    reset();Windows::Storage::ApplicationData::Current->LocalFolder->Path=std::make_shared<Platform::String>(std::wstring(Bounds::path_units,L'x'));unavailable();assert(!opens);
    reset();Windows::Storage::ApplicationData::Current->LocalFolder->Path=std::make_shared<Platform::String>(std::wstring(L"a\0b",3));unavailable();assert(!opens);
    reset();auto deps=Windows::ApplicationModel::Package::Current.value->Dependencies;deps->Size=65;unavailable();assert(!deps->reads);
    reset();add(L"Other.One",L"publisher",L"unused");deps=Windows::ApplicationModel::Package::Current.value->Dependencies;deps->grow=true;
    unavailable();assert(deps->reads==Bounds::dependencies);
    reset();Windows::ApplicationModel::Package::Current.value->Id->Publisher=std::make_shared<Platform::String>(std::wstring(513,L'x'));unavailable();
    reset();add(L"Horizon.Asset.One",L"publisher",L"asset");
    Windows::ApplicationModel::Package::Current.value->Dependencies->values[0]->InstalledLocation->Path=std::make_shared<Platform::String>(std::wstring(4097,L'x'));unavailable();
    reset();std::wstring copied;
    assert(capture([&](const Roots& roots){copied=roots.resources;Windows::ApplicationModel::Package::Current.value->InstalledLocation->Path=text(L"changed");assert(roots.resources==L"package\\resources");return true;})==Result::Captured);
    assert(copied==L"package\\resources");++scenarios;
    reset();assert(capture([](const Roots&){return false;})==Result::Unavailable);
    assert(capture([](const Roots&){throw std::runtime_error("callback");return true;})==Result::Unavailable);
    selected(L"package\\resources");++scenarios;
    reset();assert(capture([](const Roots&){assert(capture([](const Roots&){assert(false);return true;})==Result::Busy);return true;})==Result::Captured);assert(opens==1);++scenarios;
    reset();std::mutex mutex;std::condition_variable condition;bool entered=false,finish=false;
    std::thread owner([&]{assert(capture([&](const Roots&){std::unique_lock<std::mutex> lock(mutex);entered=true;condition.notify_one();condition.wait(lock,[&]{return finish;});return true;})==Result::Captured);});
    {std::unique_lock<std::mutex> lock(mutex);condition.wait(lock,[&]{return entered;});}
    assert(capture([](const Roots&){assert(false);return true;})==Result::Busy);
    {std::lock_guard<std::mutex> lock(mutex);finish=true;}condition.notify_one();owner.join();assert(opens==1);++scenarios;
    Capture isolated;assert(isolated.run([]{return true;},[]{throw std::bad_alloc();return Roots{};},[](const Roots&){assert(false);return true;})==Result::Unavailable);
    assert(isolated.run([]{return true;},[]{return Roots{L"r",L"g"};},[](const Roots&){return true;})==Result::Captured);++scenarios;
    std::cout<<"PASS "<<scenarios<<" actual-source resource capture scenarios\n";
}
