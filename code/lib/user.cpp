#include<math.h>
#include<string>
#include<time.h>
#include"user.h"
#include"ndb2.h"
#include"mylib.h"
#include"json.h"
#define USER_TOHOME "<script>window.location.href='/';</script>"
#define ll long long
#include"check48.h"
ndb2 user/*id(8B字符串)->user_*/,name2id/*char[24]->id(8B字符串)*/;
ndb2 apikey_db/*完整30位密钥->apikey_info*/;
void user_init(){
	user=ndb2_init("/web/res/pri/user.ndb2");
	name2id=ndb2_init("/web/res/pri/name2id.ndb2");//id:8
	apikey_db=ndb2_init("/web/res/pri/apikey.ndb2");
}
static inline const char* idkey(const void* id8,char* buf9){
	memcpy(buf9,id8,8);
	buf9[8]=0;
	return buf9;
}
inline char* read_user(ll* a,char* b){
	while(*b&&(*b<'0'||*b>'9')&&*b!='-')b++;
	ll x=0,f=1;
	if(*b=='-'){
		f=-1;
		b++;
	}
	while(*b&&(*b>='0'&&*b<='9'))x=x*10+*b++-'0';
	*a=x*f;
	return b;
}
static inline int min(int x,int y){
    return x<y?x:y;
}
user_* getuser(const char* get){
	const char* t=strcasestr(get,"\ncookie:");
	if(t){
		char* end=(char*)strstr(t,"\r\n"),td[10]={0};
		if(!end||end-t>20480)return 0;
		while((t=strstr(t,"id="))){
			if(t>end)break;
			memcpy(td,t+=3,8);
			user_* p1=(user_*)ndb2_got(user,td,0);
			if(p1&&ndb2_gotmaxlen(p1)<(ll)sizeof(user_))p1=(user_*)ndb2_got(user,td,sizeof(user_));
			if(p1&&memcmp(t+8,p1->cookie_rand,8)==0&&time(0)<p1->time)return p1;
		}
	}
    return 0;
}
user_* getuser_by_id(const char* id){
	if(!id)return 0;
	char kb[9]={0};
	memcpy(kb,id,8);
	user_* p1=(user_*)ndb2_got(user,kb,0);
	if(p1&&ndb2_gotmaxlen(p1)<(ll)sizeof(user_))p1=(user_*)ndb2_got(user,kb,sizeof(user_));
	return p1;
}
user_* getuser_by_apikey(const char* key){
	if(!apikey_db||strlen(key)!=30||strncmp(key,"sk-",3))return 0;
	ll* owner=(ll*)ndb2_got(apikey_db,key,0);
	if(!owner)return 0;
	ll id=__atomic_load_n(owner,__ATOMIC_ACQUIRE);
	return id?getuser_by_id((const char*)&id):0;
}
void create_apikey(user_* p,const char* name,char key[31]){
	memcpy(key,"sk-",3);
	key[30]=0;
	do{
		mylib_random_string(key+3,27);
	}while(ndb2_got(apikey_db,key,0));
	apikey_info* ap=(apikey_info*)ndb2_got(apikey_db,key,sizeof(apikey_info));
	if(!ap)return;
	memset(ap,0,sizeof(apikey_info));
	memcpy(ap->userid,p->userid,8);
	if(name)memcpy(ap->name,name,min(strlen(name),sizeof(ap->name)-1));
}
static long long apikey_useage_day(long long time){
	return (time+8*3600)/86400;//北京时间自然日
}
void apikey_adduseage(const char* key,long long tokens,long long useage){
	if(!apikey_db||!key||strlen(key)!=30)return;
	apikey_info* ap=(apikey_info*)ndb2_got(apikey_db,key,0);
	if(!ap)return;
	if(ndb2_gotmaxlen(ap)<(ll)sizeof(apikey_info)){
		ap=(apikey_info*)ndb2_got(apikey_db,key,sizeof(apikey_info));
		if(!ap)return;
	}
	long long now=time(0);
	if(apikey_useage_day(ap->time)!=apikey_useage_day(now)){
		ap->token_today=0;
		ap->useage_today=0;
		ap->calls_today=0;
	}
	ADD(&ap->token_all,tokens);
	ADD(&ap->useage_all,useage);
	ADD(&ap->token_today,tokens);
	ADD(&ap->useage_today,useage);
	ADD(&ap->calls_all,1);
	ADD(&ap->calls_today,1);
	ap->time=now;
}
void login(http_para* ssl){
	char* name=ssl->get+ssl->n,*pwd=name+strlen(name)+1;
    char c[24]={0};
    memcpy(c,name,min(23,strlen(name)));
    ll* p;
	user_* p1;
	if(!(p=(ll*)ndb2_got(name2id,c,0)))return http_send(ssl,Hok Hhtml Hc0,"User does not exist!",0);
	char kb[9];
	if(!(p1=(user_*)ndb2_got(user,idkey(p,kb),0)))return http_send(ssl,Hok Htxt Hc0,"server error! D4F",0);
	if(memcmp(pwd,p1->pwd,strlen(p1->pwd)))return http_send(ssl,Hok Hhtml Hc0,"Password Error!",0);
    char tmp[]="Set-Cookie: id=1234567812345678; Max-Age=604800; Path=/; Secure; HttpOnly\r\n";
    memcpy(tmp+15,p,8);
    if(time(0)>p1->time){
		mylib_random_string(p1->cookie_rand,8);
        p1->time=time(0)+604800;
    }
    memcpy(tmp+15+8,p1->cookie_rand,8);
    return http_send(ssl,((std::string)Hok+tmp+Hc0+Htxt).c_str(),"OK",0);
}
void reg(http_para* ssl){
	char* name=ssl->get+ssl->n,*pwd=name+strlen(name)+1,*email=pwd+strlen(pwd)+1,*phone=email+strlen(email)+1,*check=phone+strlen(phone)+1;
	{//check
		ll n,m,a[CHECK_LEN],p;
		check=read_user(&n,check);
		check=read_user(&m,check);
		if(n!=CHECK_LEN)return http_send(ssl,Hok Hc0 Htxt,"Check robot error1!",0);
		p=CHECK_LEN+rand_base1;
		p=p*rand_base+m+rand_base1;
		for(int i=0;i<CHECK_LEN;i++){
			check=read_user(a+i,check);
			p=p*rand_base+a[i]+rand_base1;
		}
		if(!check_48_(p))return http_send(ssl,Hok Hc0 Htxt,"Check robot error2!",0);
		check=read_user(&p,check);
		n=0;
		for(int i=0;i<CHECK_LEN;i++)if(p>>i&1)n+=a[i];
		if(n!=m)return http_send(ssl,Hok Hc0 Htxt,"Check robot error3!",0);
	}
	if(strlen(name)<1||strlen(name)>23)return http_send(ssl,Hok Hhtml Hc0,"Username length too long!",0);
	for(int i=0;i<(int)strlen(name);i++){
		if('0'<=name[i]&&name[i]<='9')continue;
		if('a'<=name[i]&&name[i]<='z')continue;
		if('A'<=name[i]&&name[i]<='Z')continue;
		if(name[i]!='_')return http_send(ssl,Hok Hhtml Hc0,"用户名只能包含大小写字母、数字和下划线",0);
	}
	user_ a;
	ll* p;
	memset(&a,0,sizeof(a));
	memcpy(a.name,name,strlen(name));
	memcpy(a.pwd,pwd,min(strlen(pwd),23));
	memcpy(a.email,email,min(strlen(email),79));
	memcpy(a.phone,phone,min(strlen(phone),19));
	if((p=(ll*)ndb2_got(name2id,a.name,0)))return http_send(ssl,Hok Hhtml Hc0,"This user already exists.",0);
	if(!(p=(ll*)ndb2_got(name2id,a.name,8)))return http_send(ssl,Hok Htxt Hc0,"server error! D3F",0);
	char kb[9]={0};
	do{
		mylib_random_string(kb,8);
	}while(ndb2_got(user,kb,0));
	memcpy(p,kb,8);
	user_* p1;
	if(!(p1=(user_*)ndb2_got(user,kb,sizeof(user_))))return http_send(ssl,Hok Htxt Hc0,"server error! D2F",0);
	memcpy(p1,&a,sizeof(user_));
	memcpy(p1->userid,kb,8);
	p1->userid[8]=0;
	http_send(ssl,Hok Hhtml Hc0,"OK",0);
}
void logout(http_para *ssl){
    return http_send(ssl,Hok Hc0 Hhtml "Set-Cookie: id=; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Path=/;\r\n",USER_TOHOME,0);
}
void apiuser(http_para* ssl){
    user_* puser=getuser(ssl->get);
	if(puser){
		std::string res=(std::string)"{\"name\":\""+puser->name+"\",\"admin\":"+(puser->admin?"true}":"false}");
		return http_send(ssl,Hok Hc0 Hjson,res.c_str(),0);
	}
	return http_send(ssl,Hok Hc0 Hjson,"{}",0);
}
void change_password(http_para* ssl){
    user_* puser=getuser(ssl->get);
	if(!puser)return http_send(ssl,Hok Hc0 Htxt,"Please log in first.",0);
	char* pwd=ssl->get+ssl->n,*npwd=pwd+strlen(pwd)+1;
	if(memcmp(pwd,puser->pwd,strlen(puser->pwd)))return http_send(ssl,Hok Hc0 Htxt,"Password error!",0);
    memset(puser->pwd,0,24);
    memcpy(puser->pwd,npwd,min(23,strlen(npwd)));
	mylib_random_string(puser->cookie_rand,8);
	return http_send(ssl,Hok Hc0 Htxt,"OK",0);
}
static std::string generate_file_id() {
    char buf[17]={0};
	mylib_random_string(buf,16);
    return std::string(buf);
}
void uploads_file(http_para* ssl) {
    user_* puser=getuser(ssl->get);
    if(!puser)return http_send(ssl, Hok Hc0 Hjson,"{\"error\":\"Not_Logged_In\"}", 0);
    char* file_data=ssl->get+ssl->n;
    int file_size=ssl->m;
    if(file_size<=0)return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"Empty_File\"}", 0);
    std::string file_id = generate_file_id();
    std::string full_path = "/web/res/uploads/" + file_id;
    FILE* fp = fopen(full_path.c_str(), "wb");
    if (!fp)return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"Server_Write_Error\"}", 0);
    fwrite(file_data, 1, file_size, fp);
    fclose(fp);
    std::string res = "{\"file_id\":\"" + file_id + "\"}";
    http_send(ssl, Hok Hc0 Hjson, res.c_str(), 0);
}
void download_file(http_para* ssl) {
    json_doc doc(ssl->get+ssl->n,ssl->m);
    json_const json=doc;
    if(!json.has("file_id"))return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"Invalid_Request\"}", 0);
    std::string file_id = json["file_id"].valuestring();
    if (file_id.empty() || file_id.length() > 64) {
        return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"Invalid_File_ID\"}", 0);
    }
    for (char c : file_id) {
        if (!isalnum(c)) {
            return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"Access_Denied\"}", 0);
        }
    }

    std::string full_path = "/web/res/uploads/" + file_id;
    FILE* fp = fopen(full_path.c_str(), "rb");
    if (!fp) {
        return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"File_Not_Found\"}", 0);
    }

    // 获取文件大小
    fseek(fp, 0, SEEK_END);
    long file_size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    char* buffer = (char*)malloc(file_size);
    if (!buffer) {
        fclose(fp);
        return http_send(ssl, Hok Hc0 Hjson, "{\"error\":\"Out_Of_Memory\"}", 0);
    }

    size_t read_bytes = fread(buffer, 1, file_size, fp);
    fclose(fp);

    // 以二进制流形式发送回前端
    http_send(ssl, Hok Hc0 "Content-Type: application/octet-stream\r\n", buffer, read_bytes);
    free(buffer);
}
