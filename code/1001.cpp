#include"lib/http.h"
#include"lib/user.h"
#include"lib/chat.h"
#include"lib/check48.h"
#include"lib/admin.h"
#include"lib/pay.h"
#include"lib/modeltrace.h"
// #include"lib/word.h"
#include"lib/gptapi4.h"
#include"lib/gptapi5.h"
#include"lib/gptapi6.h"
#include"lib/autotest.h"
#include"lib/mylib.h"
#include<cstdio>
#include<cstring>
#include <pthread.h>
void other(http_para* a){
    http_send(a,H404 Hc0 Htxt,"Not Found",0);
}
void apistop(http_para* a){//curl http://127.0.0.1:1001/api/stop
    if(!local_request(a))return http_send(a,Hok Hc0 Htxt,"Error: Permission Denied.",0);
    http_send(a,Hok Hc0 Htxt,"ok",0);
    http_stop(a->f);
}
int main() {
    chat_init();
    check48_init();
    gpt4_init();
    gptapi5_init();
    gptapi6_init();
    autotest_init();
    user_init();
    card_init();
    http a;
    http_init(&a);
    http_add(&a,"POST /api/chat_list ",chat_list);
    http_add(&a,"POST /api/chat_content ",chat_content);
    http_add(&a,"POST /api/chat_send ",chat_send);
    http_add(&a,"POST /api/login ",login);
    http_add(&a,"POST /api/register ",reg);
    http_add(&a,"GET /api/logout ",logout);
    http_add(&a,"POST /api/logout ",logout);
    http_add(&a,"GET /api/user ",apiuser);
    http_add(&a,"POST /api/uploads_file ",uploads_file);
    http_add(&a,"POST /api/download_file ",download_file);
    http_add(&a,"POST /api/change_password ",change_password);
    http_add(&a,"GET /api/check48 ",check48);
    // http_add(&a,"POST /api/getword ",getword);
    // http_add(&a,"POST /api/setword ",setword);
    http_add(&a,"POST /api/gpt5_model_list ",gpt5_model_list);
    http_add(&a,"POST /api/gpt5_askstable ",gpt4_askstable);

    http_add(&a,"GET /v1/models ",gpt5_models);
    http_add(&a,"GET /v1/models?",gpt5_models);

    http_add(&a,"POST /v1/responses ",gpt5_responses);
    http_add(&a,"POST /v1/responses?",gpt5_responses);
    http_add(&a,"POST /api/v1/responses ",gpt5_responses);

    http_add(&a,"POST /v1/chat/completions ",gpt5_chat_completions);
    http_add(&a,"POST /v1/chat/completions?",gpt5_chat_completions);
    http_add(&a,"POST /api/v1/chat/completions ",gpt5_chat_completions);

    http_add(&a,"POST /v1/images/generations ",gpt5_image_generations);
    http_add(&a,"POST /v1/images/generations?",gpt5_image_generations);
    http_add(&a,"POST /api/v1/images/generations ",gpt5_image_generations);

    http_add(&a,"POST /v1/videos ",gpt5_videos);
    http_add(&a,"POST /v1/videos?",gpt5_videos);
    http_add(&a,"POST /api/v1/videos ",gpt5_videos);
    http_add(&a,"GET /v1/videos/",gpt5_video_query);
    http_add(&a,"GET /api/v1/videos/",gpt5_video_query);

    http_add(&a,"POST /v1/messages ",gpt5_claude_messages);
    http_add(&a,"POST /v1/messages?",gpt5_claude_messages);
    http_add(&a,"POST /v1/v1/messages ",gpt5_claude_messages);
    http_add(&a,"POST /v1/v1/messages?",gpt5_claude_messages);
    http_add(&a,"POST /api/v1/messages ",gpt5_claude_messages);

    http_add(&a,"POST /v1beta/models/",gpt5_gemini_generate_content);
    http_add(&a,"POST /api/v1beta/models/",gpt5_gemini_generate_content);

    http_add(&a,"POST /api/gpt4_askuseage ",gpt4_askuseage);
    http_add(&a,"POST /api/gpt5_apikey ",gpt5_apikey);
    http_add(&a,"POST /api/gpt5_log_list ",gpt4_asklog);
    http_add(&a,"POST /api/gpt5_admin_log_list ",admin_log_list);
    http_add(&a,"POST /api/gpt5_admin_stable_stats ",admin_stable_stats);
    http_add(&a,"POST /api/gpt5_admin_add_token ",admin_add_token);
    http_add(&a,"POST /api/admin_card_create ",admin_card_create);
    http_add(&a,"POST /api/card_redeem ",card_redeem);
    http_add(&a,"GET /api/invoices ",invoice_list);
    http_add(&a,"POST /api/invoices ",invoice_apply);
    http_add(&a,"GET /api/invoice_download/",invoice_download);
    http_add(&a,"POST /api/gpt5_resolve ",gpt5_resolve);
    http_add(&a,"POST /api/gpt5_history_list ",gpt5_history_list);
    http_add(&a,"POST /api/gpt5_history_get ",gpt5_history_get);
    http_add(&a,"POST /api/gpt5_history_rename ",gpt5_history_rename);
    http_add(&a,"POST /api/gpt5_history_delete ",gpt5_history_delete);
    http_add(&a,"POST /api/gpt5_share ",gpt5_share);
    http_add(&a,"POST /api/modeltrace ",modeltrace);
    http_add(&a,"POST /api/gpt5_autotest_get ",autotest_get);
    http_add(&a,"POST /api/gpt5_autotest_set ",autotest_set);
    http_add(&a,"GET /api/stop ",apistop);//curl http://127.0.0.1:1001/api/stop
    http_add(&a,"POST /api/dbclean4 ",gpt5_dbclean4);//curl http://127.0.0.1:1001/api/dbclean4 -d "300"
    http_add(&a,"",other);
    return http_start(&a,INADDR_LOOPBACK,1001);//INADDR_ANY
}
