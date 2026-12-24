// The mod relies on __try catching a bad access made directly in its body. clang needs -Xclang -fasync-exceptions
// for that (without it the game would close); this fails to pass if the compiler or its flags do not do it.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <stdexcept>
#include <string>
#define NI __declspec(noinline)
NI int direct(uintptr_t p){ __try{ return *reinterpret_cast<int*>(p);}__except(EXCEPTION_EXECUTE_HANDLER){return -7;} }
NI int store(uintptr_t p){ __try{ *reinterpret_cast<int*>(p)=5; return 1;}__except(EXCEPTION_EXECUTE_HANDLER){return -7;} }
NI bool copy(uintptr_t p,void*o){ __try{ std::memcpy(o,(void*)p,8); return true;}__except(EXCEPTION_EXECUTE_HANDLER){return false;} }
NI int loop(uintptr_t p){ int s=0; __try{ for(int i=0;i<4;i++){ if(((int*)p)[i]==3) continue; s+=((int*)p)[i];} return s;}__except(EXCEPTION_EXECUTE_HANDLER){return -7;} }
NI int state(uintptr_t p){ int k=1; __try{ k=2; k+=*(int*)p; }__except(EXCEPTION_EXECUTE_HANDLER){ return k; } return -1; }
NI int vcall(uintptr_t p){ __try{ auto vt=*(uintptr_t*)p; return ((int(*)(uintptr_t))*(uintptr_t*)(vt+40))(p);}__except(EXCEPTION_EXECUTE_HANDLER){return -7;} }
NI int objects(int n){ std::string a(n,'x'); try { std::string b=a+"y"; if(n>2) throw std::runtime_error(b); return int(b.size()); } catch(const std::exception& e){ return -int(std::strlen(e.what())); } }
int main(){ char b[8]; int ok=0,g[4]={1,2,3,4}; ok+=direct(0x1230)==-7; ok+=store(0x1230)==-7; ok+=!copy(0x1230,b); ok+=loop(0x1230)==-7; ok+=vcall(0x1230)==-7; int s=state(0x1230); ok+=loop((uintptr_t)g)==7; ok+=direct((uintptr_t)g)==1; ok+=objects(1)==2; ok+=objects(5)==-6;
    printf("%s seh: %d/9\n",ok==9 && s==2?"PASS":"FAIL",ok); return ok==9 && s==2?0:1; }
