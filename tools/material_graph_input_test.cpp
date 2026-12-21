#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>
#include <json/json.h>
#include "materialgraph.h"

std::uintmax_t graphTestSizeHint=UINTMAX_MAX;
namespace {
bool track=false;
unsigned epoch=0;
size_t live,total,peak,large;
struct alignas(std::max_align_t) Allocation { size_t size; unsigned membership; };
}
void* operator new(size_t n) {
    if(n > SIZE_MAX - sizeof(Allocation)) throw std::bad_alloc();
    auto* h=static_cast<Allocation*>(std::malloc(sizeof(Allocation)+n));
    if(!h) throw std::bad_alloc();
    h->size=n; h->membership=track?epoch:0;
    if(track){live+=n; total+=n; peak=std::max(peak,live); large+=n>=256*1024;}
    return h+1;
}
void operator delete(void* p) noexcept {
    if(!p) return;
    auto* h=static_cast<Allocation*>(p)-1;
    if(h->membership && h->membership==epoch) live-=h->size;
    std::free(h);
}
void* operator new[](size_t n){return ::operator new(n);}
void operator delete[](void* p) noexcept {::operator delete(p);}
void operator delete(void* p,size_t) noexcept {::operator delete(p);}
void operator delete[](void* p,size_t) noexcept {::operator delete(p);}
static void write(const std::string& doc){std::ofstream f("fixture.graph",std::ios::binary);f.write(doc.data(),doc.size());assert(f);}
static unsigned long long hash(const std::string& s) {
    unsigned long long h=14695981039346656037ull;
    for(unsigned char c:s) {h^=c;h*=1099511628211ull;} return h;
}
static void check(const std::string& doc,bool file,bool missing=false) {
    if(file && !missing) write(doc);
    MaterialGraph g=MaterialGraph::FromMaterial(MaterialAssetData{});
    g.FunctionName="sentinel"; std::string error="previous error";
    int result=0;
    try { result=file?MaterialGraph::Load(missing?"missing.graph":"fixture.graph",g,error):MaterialGraph::Deserialize(doc,g,error); }
    catch(const Json::Exception& e){result=-1;error=e.what();}
    std::printf("%d %zu %llu %llu\n",result,error.size(),hash(error),hash(g.Serialize()));
}
int main() {
    std::printf("%s\n", JSONCPP_VERSION_STRING);
    const auto graph=MaterialGraph::FromMaterial(MaterialAssetData{}).Serialize();
    std::vector<std::string> docs={""," ","{}","null","[]","[2","{{}",graph,
        "\xef\xbb\xbf"+graph,"// hi\n"+graph,graph+" extra",graph+std::string(1,'\0')+"xxx",
        "{\"version\":1,\"nodes\":[],\"links\":[]}",R"({"version":1,"nodes":[null],"links":[]})",
        "{\"s\":\"日本語\\u0000\"}",std::string(1100,'[')+std::string(1100,']')};
    MaterialGraph linked=MaterialGraph::FromMaterial(MaterialAssetData{});
    auto outId=linked.Nodes.at(0).Id;
    const auto color=linked.AddNode(MaterialNodeKind::ColorParameter,20,80);
    auto* node=linked.FindNode(color); node->Name="星の色";
    std::string why;
    assert(linked.Connect(node->OutputPin,linked.FindNode(outId)->InputPins.at(0),why));
    linked.CreateFunction("手続き");
    docs.push_back(linked.Serialize());
    for(size_t i=0;i<graph.size();i+=std::max<size_t>(1,graph.size()/12)) docs.push_back(graph.substr(0,i));
    for(auto n:{8*1024*1024-1,8*1024*1024,8*1024*1024+1}) docs.push_back(graph+std::string(n-graph.size(),' '));
    for(const auto& d:docs) for(bool file:{false,true}) check(d,file);
    check("",true,true);
    for(auto hint : {size_t(0),size_t(1),graph.size()+7}) {
        graphTestSizeHint=hint; check(graph,true);
    }
    graphTestSizeHint=8*1024*1024-1;
    check(docs.back(),true); // Actual size is over the limit, initial size query was not.
    graphTestSizeHint=UINTMAX_MAX;
    // A valid graph with a large field, e.g. long embedded custom source; ignored here to isolate ingestion.
    std::string big=graph; big.insert(big.find('{')+1,"\"fixture\":\""+std::string(3*1024*1024,'a')+"\",");
    write(big);
    for(bool file:{true,false}) {
        MaterialGraph g; std::string err;
        live=total=peak=large=0; ++epoch; track=true;
        bool ok=file?MaterialGraph::Load("fixture.graph",g,err):MaterialGraph::Deserialize(big,g,err);
        track=false; assert(ok);
        std::printf("%s %zu %zu %zu\n",file?"file":"memory",total,peak,large);
    }
}
