#include <fcntl.h>
#include <netdb.h>
#include <cstdlib>
#include <cerrno>
#include <iostream>
#include <iomanip>
#include <ctime>
#include <set>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <chrono>
#include <algorithm>
#include <stdexcept>
#include <openssl/sha.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <signal.h>
using namespace std; namespace fs=std::filesystem;
string hashdata(const string& s){unsigned char h[32]; SHA256((const unsigned char*)s.data(),s.size(),h); string r; char b[3]; for(auto c:h){snprintf(b,3,"%02x",c);r+=b;}return r;}
void io(int fd,char* p,size_t n,bool write){while(n){auto k=write?send(fd,p,n,0):recv(fd,p,n,0);if(k<=0)throw runtime_error("socket closed");p+=k;n-=k;}}
void put(int fd,string s){uint32_t n=htonl(s.size());io(fd,(char*)&n,4,true);io(fd,s.data(),s.size(),true);}
string get(int fd){uint32_t n;io(fd,(char*)&n,4,false);n=ntohl(n);if(n>16*1024*1024)throw runtime_error("frame too large");string s(n,'\0');io(fd,s.data(),n,false);return s;}
string rpc(int port,string s){int fd=socket(AF_INET,SOCK_STREAM,0);timeval tv{10,0};setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv);setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(port);a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);try{if(getenv("DFSS_DOCKER")){string host=port==9000?"master":"node"+to_string(port-9000);addrinfo hints{},*res=nullptr;hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;if(getaddrinfo(host.c_str(),nullptr,&hints,&res))throw runtime_error("DNS: "+host);a.sin_addr=((sockaddr_in*)res->ai_addr)->sin_addr;freeaddrinfo(res);}if(connect(fd,(sockaddr*)&a,sizeof a))throw runtime_error("connect");put(fd,s);auto r=get(fd);close(fd);return r;}catch(...){close(fd);throw;}}
template<class F> void serve(int port,F f){int fd=socket(AF_INET,SOCK_STREAM,0),yes=1;setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes);sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(port);a.sin_addr.s_addr=htonl(getenv("DFSS_DOCKER")?INADDR_ANY:INADDR_LOOPBACK);if(::bind(fd,(sockaddr*)&a,sizeof a)||::listen(fd,64))throw runtime_error("listen");while(true){int c=accept(fd,nullptr,nullptr);if(c<0)continue;thread([c,f]{try{put(c,f(get(c)));}catch(...){ }close(c);}).detach();}}
string readfile(string p){ifstream f(p,ios::binary);if(!f)throw runtime_error("read failed");return string(istreambuf_iterator<char>(f),{});}
void writefile(string p,string s){ofstream f(p,ios::binary|ios::trunc);f.write(s.data(),s.size());f.close();if(!f)throw runtime_error("write failed");}
struct Chunk{string id;vector<int> nodes;};struct Record{int priority;vector<Chunk> chunks;};map<string,Record> records;map<int,chrono::steady_clock::time_point> nodes;mutex mu;string db; map<string,unsigned long> accesses; map<string,chrono::steady_clock::time_point> waiting;
bool alive(int p){return nodes.count(p)&&chrono::steady_clock::now()-nodes[p]<chrono::seconds(6);}
void sync_parent(const string& path){auto parent=fs::path(path).parent_path();if(parent.empty())parent=".";int fd=open(parent.c_str(),O_RDONLY);if(fd<0)throw runtime_error("open directory");int rc=fsync(fd);close(fd);if(rc)throw runtime_error("directory sync");}
void durable_replace(const string& path,const string& data){string tmp=path+".tmp";int fd=open(tmp.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0600);if(fd<0)throw runtime_error("open metadata");size_t off=0;while(off<data.size()){ssize_t n=::write(fd,data.data()+off,data.size()-off);if(n<0&&errno==EINTR)continue;if(n<=0){close(fd);throw runtime_error("metadata write");}off+=n;}int rc=fsync(fd);int cc=close(fd);if(rc||cc)throw runtime_error("metadata sync");fs::rename(tmp,path);sync_parent(path);}
void clear_wal(){fs::remove(db+".wal");sync_parent(db);}
void save(){ostringstream o;for(auto &[name,r]:records){o<<name<<' '<<r.priority<<' '<<r.chunks.size()<<'\n';for(auto &c:r.chunks){o<<c.id<<' '<<c.nodes.size();for(int p:c.nodes)o<<' '<<p;o<<'\n';}}auto payload=o.str();durable_replace(db+".wal",hashdata(payload)+"\n"+payload);durable_replace(db,payload);clear_wal();}
void load(){if(fs::exists(db+".wal")){auto payload=readfile(db+".wal");auto pos=payload.find('\n');if(pos!=64||hashdata(payload.substr(pos+1))!=payload.substr(0,pos))throw runtime_error("invalid WAL"); durable_replace(db,payload.substr(pos+1)); clear_wal(); cout<<"[WAL RECOVERED]"<<endl;}ifstream f(db);string name;int pri;size_t n,k;while(f>>name>>pri>>n){Record r{pri,{}};while(n--){Chunk c;f>>c.id>>k;while(k--){int p;f>>p;c.nodes.push_back(p);}r.chunks.push_back(c);}records[name]=r;}}
vector<int> placement(string id){vector<pair<string,int>> ring;for(auto &[p,t]:nodes)if(alive(p))for(int i=0;i<32;i++)ring.push_back({hashdata(to_string(p)+":"+to_string(i)),p});sort(ring.begin(),ring.end());vector<int> out;if(ring.empty())return out;auto it=lower_bound(ring.begin(),ring.end(),make_pair(id,0));size_t start=it-ring.begin();for(size_t i=0;i<ring.size();i++){int p=ring[(start+i)%ring.size()].second;if(find(out.begin(),out.end(),p)==out.end())out.push_back(p);}return out;}
int rf(int p){return p==3?4:p==2?3:2;}
map<string,vector<chrono::steady_clock::time_point>> recent;
map<string,bool> hot;
int desired(const string& name,int pri){return rf(pri)+(hot[name]?1:0);}
void update_heat(const string& name){auto &v=recent[name];auto now=chrono::steady_clock::now();v.erase(remove_if(v.begin(),v.end(),[&](auto t){return now-t>chrono::seconds(60);}),v.end());if(v.size()>=5)hot[name]=true;else if(v.size()<=1)hot[name]=false;}

string master(string s){lock_guard<mutex> l(mu);istringstream in(s);string op,name;in>>op;if(op=="HB"){int p;in>>p;nodes[p]=chrono::steady_clock::now();return "OK";}if(op=="POLICY"){string r;for(auto &[n,v]:records){update_heat(n);r+=n+" priority="+to_string(v.priority)+" target="+to_string(desired(n,v.priority))+" recent="+to_string(recent[n].size())+"\n";}return r;}if(op=="LS"){string r;for(auto &[n,v]:records)r+=n+"\n";return r;}if(op=="STATUS"){string r;for(auto &[p,t]:nodes)r+=to_string(p)+(alive(p)?" UP\n":" DOWN\n");return r;}in>>name;if(op=="PLAN"){int pri;string id;in>>pri>>id;auto ps=placement(id);if(ps.size()<(size_t)rf(pri))return "ERR insufficient nodes";string r;for(int i=0;i<rf(pri);i++)r+=to_string(ps[i])+" ";return r;}if(op=="COMMIT"){int pri;size_t n,k;in>>pri>>n;Record r{pri,{}};while(n--){Chunk c;in>>c.id>>k;while(k--){int p;in>>p;c.nodes.push_back(p);}r.chunks.push_back(c);}if(!in)return "ERR malformed";if(records.count(name)){auto &old=records[name];bool same=old.priority==r.priority&&old.chunks.size()==r.chunks.size();for(size_t i=0;same&&i<r.chunks.size();++i)same=old.chunks[i].id==r.chunks[i].id;if(!same)return "ERR exists with different content";save();return "OK";}records[name]=r;save();return "OK";}if(op=="GET"&&records.count(name)){++accesses[name];recent[name].push_back(chrono::steady_clock::now());update_heat(name);ostringstream o;auto &r=records[name];o<<r.chunks.size()<<'\n';for(auto &c:r.chunks){o<<c.id<<' '<<c.nodes.size();for(int p:c.nodes)o<<' '<<p;o<<'\n';}return o.str();}return "ERR";}
void logevent(const string& message){
    auto now=chrono::system_clock::now(); auto t=chrono::system_clock::to_time_t(now);
    tm local{}; localtime_r(&t,&local);
    auto ms=chrono::duration_cast<chrono::milliseconds>(now.time_since_epoch()).count()%1000;
    cerr<<put_time(&local,"%Y-%m-%d %H:%M:%S")<<'.'<<setfill('0')<<setw(3)<<ms<<setfill(' ')<<" "<<message<<endl;
}
void repair(){
    set<int> previously_up;
    auto last_scrub=chrono::steady_clock::now();
    while(true){
        this_thread::sleep_for(chrono::seconds(2));
        unique_lock<mutex> l(mu);
        bool scrub=chrono::steady_clock::now()-last_scrub>=chrono::seconds(60);
        if(scrub) last_scrub=chrono::steady_clock::now();
        set<int> up;
        for(auto &[p,t]:nodes) if(alive(p)) up.insert(p);
        for(int p:previously_up) if(!up.count(p)) logevent("[NODE DOWN] "+to_string(p));
        for(int p:up) if(!previously_up.count(p)) logevent("[NODE UP] "+to_string(p));
        previously_up=up;
        struct Job{int priority; string name; Chunk* chunk; double score;};
        vector<Job> jobs;
        map<int,size_t> load_count;
        for(auto &[n,r]:records) update_heat(n);
        for(auto &[n,r]:records) for(auto &c:r.chunks){
            int healthy=0; for(int p:c.nodes) if(up.count(p)){++healthy;++load_count[p];}
            int deficit=max(0,desired(n,r.priority)-healthy);
            string key=n+":"+c.id;
            if(deficit) waiting.try_emplace(key,chrono::steady_clock::now()); else waiting.erase(key);
            double age=deficit?chrono::duration<double>(chrono::steady_clock::now()-waiting[key]).count():0;
            double score=100*r.priority+40*deficit+min(50.0,5.0*accesses[n])+min(120.0,age)+(healthy==1?1000:0);
            if(healthy!=(size_t)desired(n,r.priority)||healthy!=c.nodes.size()||scrub) jobs.push_back({r.priority,n,&c,score});
        }
        stable_sort(jobs.begin(),jobs.end(),[](const Job& a,const Job& b){return a.score>b.score;});
        bool changed=false;
        for(auto &job:jobs){
            auto pri=job.priority; auto c=job.chunk;
            vector<int> good; string data;
            for(int p:c->nodes) if(alive(p)){
                l.unlock();
                try{auto v=rpc(p,"GET "+c->id);if(hashdata(v)==c->id){good.push_back(p);data=v;}}catch(...){}
                l.lock();
            }
            if(good.empty()) continue;
            auto candidates=placement(c->id);
            stable_sort(candidates.begin(),candidates.end(),[&](int a,int b){return load_count[a]<load_count[b];});
            for(int p:candidates){
                if(good.size()>=(size_t)desired(job.name,pri)) break;
                if(find(good.begin(),good.end(),p)!=good.end()) continue;
                auto start=chrono::steady_clock::now();
                string label=" score="+to_string(job.score)+" priority="+to_string(pri)+" file="+job.name+" chunk="+c->id+" target="+to_string(p);
                logevent("[REPAIR START]"+label);
                try{
                    l.unlock();
                    string response;
                    try{response=rpc(p,"PUT "+c->id+"\n"+data);}catch(...){l.lock();throw;}
                    l.lock();
                    if(response!="OK") throw runtime_error("PUT rejected");
                    good.push_back(p); ++load_count[p];
                    auto elapsed=chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now()-start).count();
                    logevent("[REPAIR OK]"+label+" duration_ms="+to_string(elapsed));
                }catch(const exception& e){logevent("[REPAIR ERROR]"+label+" reason="+e.what());}
            }
            if(good.size()>(size_t)desired(job.name,pri)){good.resize(desired(job.name,pri));logevent("[POLICY DOWNSCALE] file="+job.name+" chunk="+c->id);}
            if(good!=c->nodes){c->nodes=good;changed=true;}
        }
        if(changed)try{save();}catch(const exception& e){logevent(string("[METADATA ERROR] ")+e.what());}
    }
}
int main(int argc,char**argv){signal(SIGPIPE,SIG_IGN);try{if(argc<3)throw runtime_error("see README");string mode=argv[1];int port=stoi(argv[2]);if(port<1||port>65535)throw runtime_error("invalid port");if((mode=="master"&&argc!=4)||(mode=="node"&&argc!=5)||(mode=="upload"&&argc!=6)||(mode=="download"&&argc!=5)||((mode=="ls"||mode=="status"||mode=="policy")&&argc!=3))throw runtime_error("invalid arguments; see README");if(mode!= "master"&&mode!="node"&&mode!="upload"&&mode!="download"&&mode!="ls"&&mode!="status"&&mode!="policy")throw runtime_error("unknown mode");if(mode=="master"){db=argv[3];load();thread(repair).detach();serve(port,master);}else if(mode=="node"){int mp=stoi(argv[3]);string dir=argv[4];fs::create_directories(dir);thread([=]{while(true){try{rpc(mp,"HB "+to_string(port));}catch(...){}this_thread::sleep_for(chrono::seconds(2));}}).detach();serve(port,[=](string s){auto pos=s.find('\n');istringstream in(s.substr(0,pos));string op,id;in>>op>>id;if(id.size()!=64||id.find_first_not_of("0123456789abcdef")!=string::npos)return string("ERR");string path=dir+"/"+id;if(op=="GET")return readfile(path);if(op=="PUT"&&pos!=string::npos){string data=s.substr(pos+1);if(hashdata(data)!=id)return string("ERR integrity");static mutex m;lock_guard<mutex> l(m);writefile(path+".tmp",data);fs::rename(path+".tmp",path);return string("OK");}return string("ERR");});}else if(mode=="upload"){string name=argv[3];int pri=stoi(argv[5]);if(pri<1||pri>3)throw runtime_error("priority must be 1, 2 or 3");if(name.empty()||name.find_first_of(" \t\r\n")!=string::npos)throw runtime_error("remote name must not contain whitespace");ifstream f(argv[4],ios::binary);if(!f)throw runtime_error("input");vector<Chunk> chunks;while(f){string data(1024*1024,'\0');f.read(data.data(),data.size());data.resize(f.gcount());if(data.empty())break;Chunk c{hashdata(data),{}};auto plan=rpc(port,"PLAN "+name+" "+to_string(pri)+" "+c.id);istringstream in(plan);int p;while(in>>p){if(rpc(p,"PUT "+c.id+"\n"+data)!="OK")throw runtime_error("put");c.nodes.push_back(p);}if(c.nodes.size()!=(size_t)rf(pri))throw runtime_error(plan);chunks.push_back(c);}ostringstream o;o<<"COMMIT "<<name<<' '<<pri<<' '<<chunks.size();for(auto &c:chunks){o<<' '<<c.id<<' '<<c.nodes.size();for(int p:c.nodes)o<<' '<<p;}auto r=rpc(port,o.str());if(r!="OK")throw runtime_error(r);cout<<r<<endl;}else if(mode=="download"){istringstream in(rpc(port,"GET "+string(argv[3])));size_t n,k;if(!(in>>n))throw runtime_error("not found");string target=argv[4], temp=target+".dfss-part-"+to_string(getpid()); struct Cleanup{string path; ~Cleanup(){error_code ec;fs::remove(path,ec);}} cleanup{temp}; ofstream out(temp,ios::binary|ios::trunc);if(!out)throw runtime_error("cannot open output");while(n--){string id;in>>id>>k;bool ok=false;while(k--){int p;in>>p;if(!ok)try{auto d=rpc(p,"GET "+id);if(hashdata(d)==id){out.write(d.data(),d.size());if(!out)throw runtime_error("output write failed");ok=true;}}catch(...){}}if(!ok)throw runtime_error("unavailable chunk");}out.close();if(!out)throw runtime_error("output write failed");fs::rename(temp,target);}else cout<<rpc(port,mode=="ls"?"LS":mode=="policy"?"POLICY":"STATUS");}catch(exception&e){cerr<<e.what()<<endl;return 1;}}
