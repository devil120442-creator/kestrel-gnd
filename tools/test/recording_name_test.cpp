#include "dvr/recording_name.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
namespace fs=std::filesystem;
void check(bool ok,const char*m){if(!ok)throw std::runtime_error(m);}
int main(){
 using namespace dvr;
 check(numbered_recording_number("fpvOS_0001.mp4")==1,"basic");
 check(numbered_recording_number("fpvOS_0123_screen.mp4")==123,"screen");
 check(numbered_recording_number("fpvOS_20261213_120000.mp4")==0,"timestamp not number");
 check(numbered_recording_number("fpvOS_20261213_120000.log")==0,"log not number");
 check(numbered_recording_number("fpvOS_0007.mp4.telemetry.jsonl")==7,"sidecar");
 check(numbered_recording_number("fpvOS_123.h265")==0,"short digits");
 check(numbered_recording_number("fpvOS_10000.mp4")==10000,"widen");
 check(numbered_recording_number("kestrel_0009.mp4")==0,"prefix");
 auto dir=fs::temp_directory_path()/"cx10-rec-name-test";
 fs::remove_all(dir); fs::create_directories(dir);
 check(numbered_recording_path(dir.string(),".mp4")==dir.string()+"/fpvOS_0001.mp4","first");
 std::ofstream(dir/"fpvOS_20261213_120000.mp4");
 std::ofstream(dir/"fpvOS_0003.mp4");
 std::ofstream(dir/"fpvOS_0005.mp4.telemetry.jsonl"); // deleted clip, sidecar left
 check(next_recording_number(dir.string())==6,"past sidecar, timestamp ignored");
 check(numbered_recording_path(dir.string(),".mp4")==dir.string()+"/fpvOS_0006.mp4","next path");
 check(numbered_recording_path(dir.string(),".mp4",true)==dir.string()+"/fpvOS_0006_screen.mp4","screen path");
 std::ofstream(dir/"fpvOS_0006.mp4");
 check(numbered_recording_path(dir.string(),".h265")==dir.string()+"/fpvOS_0007.h265","raw next");
 fs::remove_all(dir);
 puts("recording_name_test OK");
}
