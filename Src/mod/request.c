/* 
    *  Copyright 2023 Ajax
    *
    *  Licensed under the Apache License, Version 2.0 (the "License");
    *  you may not use this file except in compliance with the License.
    *
    *  You may obtain a copy of the License at
    *
    *    http://www.apache.org/licenses/LICENSE-2.0
    *    
    *  Unless required by applicable law or agreed to in writing, software
    *  distributed under the License is distributed on an "AS IS" BASIS,
    *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    *  See the License for the specific language governing permissions and
    *  limitations under the License. 
    *
    */

/*
 * 请求解析模块
 *
 * 将 HTTP/1.1 原始字节流解析为 request_t 结构体，
 * 包括方法、路径、查询参数、请求头、Body 及 multipart 表单数据。
 */

#include "request.h"
#include "gzip.h"
#include "../lib/string_view/string_view.h"

/* req_parse_multi_part 状态机：解析器的当前阶段 */
enum mp_state {
	MP_DONE             =   1,  /* 解析完成或提前终止                    */
	MP_SCAN_DASH        =  10,  /* 等待 '--' 边界前缀                    */
	MP_COLLECT_BOUNDARY =  11,  /* 收集 boundary 字符串                  */
	MP_HDR_KEY          =  20,  /* 读取 disposition 头字段名             */
	MP_HDR_VAL          =  21,  /* 读取 disposition 头字段值             */
	MP_PARAM_KEY        =  22,  /* 读取参数键（name 或 filename）        */
	MP_PARAM_SKIP_QUOTE = 235,  /* 跳过参数值的起始 '"'                  */
	MP_PARAM_VAL        =  23,  /* 读取参数值                            */
	MP_PARAM_END        =  24,  /* 参数结束，等待 ';' 或 CRLF           */
	MP_SKIP_LF          =  25,  /* 跳过头部 CRLF 的 LF                  */
	MP_SKIP_BLANK_CR    =  26,  /* 跳过空行的 CR                        */
	MP_SKIP_BLANK_LF    =  27,  /* 跳过空行的 LF，之后进入 body         */
	MP_BODY_DATA        =  28,  /* 读取 part 的 body 内容               */
	MP_VERIFY_BOUNDARY  =  90   /* 校验收集到的 boundary 字符串         */
};

/* 当前字符的写入动作 */
enum mp_write {
	WR_NONE   = 0,  /* 空闲：本轮迭代结束时清零 temp[]               */
	WR_TEMP   = 1,  /* 将 *p 追加到 temp[]（头部/参数解析）          */
	WR_BODY   = 2,  /* 将 *p 追加到 part->data[]（body 内容）        */
	WR_COMMIT = 3   /* part 结束：记录 length，重置 k                */
};

void req_parse_multi_part (request_t *request, char *boundary ) 
{
	
	char *p = NULL;
	p = request->body.body;
	
	/* 状态变量：控制当前字符的写入动作 */
	enum mp_state state = MP_SCAN_DASH;
	enum mp_write write = WR_NONE;
	
	/* 临时字符串缓冲区，收集 header/param 的当前 token */
	char temp[1024] = {'\0'};
	int i = 0;
	
	/* body 内容写入偏移量 */
	int k = 0 ;
	
	/* 标记当前解析的是 name(1) 还是 filename(2) */
	int name_or_filename = 0;
	
	/* 已解析的 part 数量，-1 表示尚未开始 */
	int mul_num = -1;
	
	int boundary_len;
	boundary_len = strlen(boundary);
	/* RFC 2046 规定 boundary 最长 70 字节，此处扩大到 128 以兼容各实现 */
	char b[128];

	
	while(1){
		/* body 缓冲区已 null-terminated，遇到结尾字节即停止，防止越界 */
		if (*p == '\0') break;
		switch(state){
			
			case MP_SCAN_DASH:
				if(*p == '-' && *(p+1) == '-'){
					/* 超出 part 数量上限，终止解析 */
					if(mul_num + 1 >= MULTI_PART_MAX_NUM) {
						state = MP_DONE;
						break;
					}
					/* 跳过第二个 '-'，使 MP_COLLECT_BOUNDARY 从 boundary 第一个字符开始收集 */
					p++;
					state = MP_COLLECT_BOUNDARY;
					mul_num++;
				}
				break;
			case MP_COLLECT_BOUNDARY:
				/* 不过滤破折号：WebKit boundary 本身带 '----' 前缀；
				 * 结束边界（boundary--）在 MP_VERIFY_BOUNDARY 中统一判断 */
				write = WR_TEMP;
				if(*p == '\r' && *(p+1) == '\n'){
					state = MP_VERIFY_BOUNDARY;
					write = WR_NONE;
				}
				break;
			case MP_HDR_KEY:
				if(*p == '\n'){
					write = WR_NONE;
				}else{
					write = WR_TEMP;
				}
				if(*p == ':'){
					/* 写入 dis.key，防止溢出 */
					strncpy(request->multi[mul_num]->dis.key, temp, 31);
					request->multi[mul_num]->dis.key[31] = '\0';
					write = WR_NONE;
					state = MP_HDR_VAL;
				}
				break;
			case MP_HDR_VAL:
				if(*p == ' '){
					write = WR_NONE;
				}else{ 
					write = WR_TEMP; 
				}
				if(*p == ';'){
					/* 写入 dis.data，防止溢出 */
					strncpy(request->multi[mul_num]->dis.data, temp, 63);
					request->multi[mul_num]->dis.data[63] = '\0';
					write = WR_NONE;
					state = MP_PARAM_KEY;
				}
				break;
			case MP_PARAM_KEY:
				/* 遇到空格不写入 */
				if(*p == ' '){
					write = WR_NONE;
				}else{
					write = WR_TEMP;
				}
				if(*p == '=' && *(p+1) == '"'){
					if(strcmp(temp, "name")==0){
						strcpy(request->multi[mul_num]->name.key, temp);
						name_or_filename = 1;
					}else if(strcmp(temp, "filename")==0){
						strcpy(request->multi[mul_num]->filename.key, temp);
						name_or_filename = 2;
					}
					write = WR_NONE;
					state = MP_PARAM_SKIP_QUOTE;
				}
				break;
			case MP_PARAM_SKIP_QUOTE:
				/* 跳过参数值的起始 '"' */
				state = MP_PARAM_VAL;
				break;
			case MP_PARAM_VAL:
				write = WR_TEMP;
				if(*p == '"'){
					/* 写入 name.data 或 filename.data，防止溢出 */
					if(name_or_filename == 1){
						strncpy(request->multi[mul_num]->name.data, temp, 255);
						request->multi[mul_num]->name.data[255] = '\0';
					}else if(name_or_filename == 2){
						strncpy(request->multi[mul_num]->filename.data, temp, 255);
						request->multi[mul_num]->filename.data[255] = '\0';
					}
					write = WR_NONE;
					state = MP_PARAM_END;
				}
				break;
			case MP_PARAM_END:
				if(*p == ';'){
					state = MP_PARAM_KEY;  /* 还有更多参数，继续解析 */
				}
				if(*p == '\r' && *(p+1) == '\n'){
					state = MP_SKIP_LF;
				}
				break;
			case MP_SKIP_LF:
				/* 跳过头部 CRLF 的 LF */
				state = MP_SKIP_BLANK_CR;
				break;
			case MP_SKIP_BLANK_CR:
				/* 跳过空行的 CR */
				state = MP_SKIP_BLANK_LF;
				break;
			case MP_SKIP_BLANK_LF:
				/* 跳过空行的 LF，之后进入 body 读取 */
				state = MP_BODY_DATA;
				break;
			case MP_BODY_DATA:
				write = WR_BODY;
				if(*p == '\r' && *(p+1) == '\n'){
					/* boundary_len 可能超出 b[] 容量，安全截断 */
					int safe_len = (boundary_len < 127) ? boundary_len : 127;
					memset(b, 0, sizeof(b));
					memcpy(b, p+4, safe_len);
					b[safe_len] = '\0';
					if(strcmp(boundary, b) == 0){
						write = WR_COMMIT;
						state = MP_SCAN_DASH;
					}
				}
				break;
		}
		if(state == MP_VERIFY_BOUNDARY){
			int _blen = (int)strlen(boundary);
			if(strcmp( temp, boundary ) == 0){
				/* 普通 part 边界，分配内存并继续解析 */
				state = MP_HDR_KEY;
				request->multi[mul_num] = (struct Multipart *)calloc(1, sizeof(struct Multipart));
				size_t part_cap = request->body.length > 0 ? (size_t)request->body.length : MULTI_PART_MAX;
				/* 为本 part 分配 data 缓冲区，由 req_free() 负责释放 */
				request->multi[mul_num]->data=(char *)malloc(part_cap + 1);
				memset(request->multi[mul_num]->data, 0, part_cap + 1);
			} else if(strncmp(temp, boundary, _blen) == 0 &&
			           temp[_blen] == '-' && temp[_blen+1] == '-') {
				/* 终止边界（boundary--），解析完成；
				 * MP_SCAN_DASH 已将 mul_num 加一，此处回退 */
				mul_num--;
				state = MP_DONE;
			} else {
				break;	/* 无法识别的边界，停止解析 */
			}
		}

		if(write == WR_BODY){
			/* 防止 k 越界 data 缓冲区 */
				int _part_cap = request->body.length > 0 ? request->body.length : MULTI_PART_MAX;
				if(k < _part_cap - 1) {
				request->multi[mul_num]->data[k] = *p;
				k++;
			}
		}else if(write == WR_TEMP){
			/* 防止 i 越界 temp[] */
			if(i < (int)(sizeof(temp) - 1)) {
				temp[i] = *p;
				i++;
			}
		}else if(write == WR_COMMIT){
			request->multi[mul_num]->length = k;
			k = 0;
			write = WR_NONE;
		}else{
			if(i){
				i = 0;
				memset(temp, 0, 1024);
			}
		}
		p ++;
		if(state == MP_DONE)
			break;
	}

	request->multi_part_num = mul_num;

	/* 调试输出 */
	printf("[multipart] mul_num=%d  boundary=[%s]\n", mul_num, boundary);
	for(int dbg = 0; dbg <= mul_num; dbg++) {
		if(!request->multi[dbg]) { printf("  [%d] NULL\n", dbg); continue; }
		printf("  [%d] name='%s'  filename='%s'  length=%d\n",
			dbg,
			request->multi[dbg]->name.data,
			request->multi[dbg]->filename.data,
			request->multi[dbg]->length);
	} 
#ifdef MULTI_DEBUG
	printf("---------------------MULTI-DEBUG--------------------\n");
	for(; mul_num >= 0; mul_num --){
		
	printf("%s  : %s\n", request->multi[mul_num]->dis.key,request->multi[mul_num]->dis.data);
	printf("%s  : %s\n", request->multi[mul_num]->name.key,request->multi[mul_num]->name.data);
	printf("%s  : %s\n", request->multi[mul_num]->filename.key,request->multi[mul_num]->filename.data);
	printf("Length: %d\n", request->multi[mul_num]->length );
	printf("DATA: %#x\n", &(request->multi[mul_num]->data) );
	
	}
	printf("---------------------MULTI-DEBUG--------------------\n");
#endif
}


void req_parse_init (request_t *request) {
	request->query        = hm_new(hm_hash_str, hm_eq_str);
	request->params       = hm_new(hm_hash_str, hm_eq_str);
	request->route_params = NULL;
	request->body.body    = NULL;
	request->body.length  = 0;
}


void req_parse_http(request_t *request, char *data )
{
	
	/* p 指向当前解析位置 */
	char *p;
	p = data;   
	
	/* 解析状态 */
	HTTP_PARSE_STATE state = PARSE_START;  
	
	int write = 0;
	char temp[512] = {'\0'};
	int i = 0;
	
	/* 初始化 multi_part_num、query 和 param */
	request->multi_part_num = -1;		/* -1 表示没有 multipart */
	
	char *pending_qkey = NULL;   /* 暂存 query key，等 value 解析后再插入 */
	char *pending_pkey = NULL;   /* 暂存 header key，等 value 解析后再插入 */

	char *cls = NULL;   /* Content-Length */
	char *cts = NULL;   /* Content-Type   */
	
	
	for(int t=0; t < MULTI_PART_MAX_NUM; t++)
		request->multi[t] = NULL;
	
	
	while( *p != '\0' ) {
				
		switch( state ){
			case PARSE_START:
				if( *p >= 'A' && *p <= 'Z' ){
					write = 1;
					state = PARSE_METHOD;
				}else{
					state = PARSE_INVALID;			/* 首字母必须是大写字母 */
				}
				break;
			case PARSE_METHOD:
				if( *p == ' ') {
					write = 0;
					state = PARSE_PATH_START;
					strncpy(request->method, temp, HTTP_METHOD_MAX - 1);
					request->method[HTTP_METHOD_MAX - 1] = '\0';
				}
				break;
			
			/* 处理请求路径 */
			case PARSE_PATH_START:
				if( *p == '/'){
					write = 1;
					state = PARSE_PATH;
				}else{
					state = PARSE_INVALID;			/* path 必须以 '/' 开头 */
				}
				break;
			case PARSE_PATH:
				if( *p == '?'){
					write = 0;
					state = PARSE_QUERY_START;
					strncpy(request->path, temp, HTTP_URI_MAX - 1);
					request->path[HTTP_URI_MAX - 1] = '\0';
				}
				if( *p == ' '){
					write = 0;
					state = PARSE_PV_START;
					strncpy(request->path, temp, HTTP_URI_MAX - 1);
					request->path[HTTP_URI_MAX - 1] = '\0';
				}
				break;
			
			/* 处理 query 字符串 */
			case PARSE_QUERY_START:
				/* 上一个字符遇到 '?' 或 '&' */
				write = 1;
				if( *p == '=' ){
					/* key=value 形式：保存 key，进入读取 value */
					write = 0;
					pending_qkey = (char*) malloc(strlen(temp) + 1);
					strcpy(pending_qkey, temp);
					state = PARSE_QUERY_TEMP;
				} else if( *p == ' ' ){
					/* query 结束且无 '=' 的孤立 key，跳过进入协议版本解析 */
					write = 0;
					if (pending_qkey) { free(pending_qkey); pending_qkey = NULL; }
					state = PARSE_PV_START;
				} else if( *p == '&' ){
					/* 无值的 key，继续解析下一个 query 参数 */
					write = 0;
				}
				break;
			case PARSE_QUERY_TEMP:
				write = 1;
				if( *p == '&'){
					char *qval = (char*) malloc(strlen(temp) + 1);
					strcpy(qval, temp);
					hm_set(request->query, pending_qkey, qval);
					pending_qkey = NULL;
					write = 0;
					state = PARSE_QUERY_START;
				}
				if (*p == ' '){
					char *qval = (char*) malloc(strlen(temp) + 1);
					strcpy(qval, temp);
					hm_set(request->query, pending_qkey, qval);
					pending_qkey = NULL;
					write = 0;
					state = PARSE_PV_START;
				}
				break;
			

			/* 解析协议名和版本号 */
			case PARSE_PV_START:
				write = 1;
				if(*p == '/'){
					write = 0;
					strcpy(request->protocol, temp);
					state = PARSE_PV_TEMP;
				}
				break;
			case PARSE_PV_TEMP:
				write = 1;
				if(*p == '\r' && *(p+1) == '\n'){
					write = 0;
					strcpy(request->version, temp);
					state = PARSE_PARAM_START;
				}
				break;
			

			/* 解析请求头字段 */
			case PARSE_PARAM_START:
				/* 跳过行首的 '\n' */
				state = PARSE_PARAM1;
				break;
			case PARSE_PARAM1:
				/* 大小写均收集，避免小写开头的 header 名被丢弃 */
				write = 1;
				if(*p == ':'){
					write = 0;
					pending_pkey = (char*) malloc(strlen(temp) + 1);
					strcpy(pending_pkey, temp);
					state = PARSE_PARAM2;
				}
				if(*p == '\r' && *(p+1) == '\n'){		/* 遇到空行，进入 body 解析 */
					write = 0;   /* 必须清零 write，防止 '\r' 被写入 temp */
					state = PARSE_BODY_START;
				}
				break;
			case PARSE_PARAM2:
				/* 跳过 ':' 后的空格 */
				state = PARSE_PARAM3;
				break;
			case PARSE_PARAM3:
				write = 1;
				if(*p == '\r' && *(p+1) == '\n'){
					write = 0;
					char *pval = (char*) malloc(strlen(temp) + 1);
					strcpy(pval, temp);
					hm_set(request->params, pending_pkey, pval);
					pending_pkey = NULL;
					state = PARSE_PARAM_START;
				}
				break;


			/* 解析请求体 */
			case PARSE_BODY_START:
				/* 跳过空行的 '\n' */
				if(strcmp(request->method,"POST") == 0){			
					state = PARSE_BODY;
				}
				else{							/* \r\n\r\n 之后无正文 */
					state = 1;
					request->body.length = 0;
					request->body.body = NULL;
				}
				break;
			case PARSE_BODY:
				
				cls = (char*)hm_get(request->params, "Content-Length");
				if ( cls != NULL) {
					int len = atoi(cls);
					if( len > 0 && len <= HTTP_BODY_MAX) {
						request->body.length = len;
						request->body.body=(char *)malloc(len + 1);
						memset(request->body.body, 0, len + 1 );
						memcpy(request->body.body, p, len);
					} else {
						printf("too big %d Bytes\n", len);
					}
				}
				
				if (request->body.body != NULL) {
					cts = hm_get(request->params, "Content-Type");
					if( cts != NULL) {
						if(strstr(cts, "multipart/form-data") != NULL){
							char *b;
							char boundary[64];
							b = strstr(cts, "boundary=");
							memset(boundary, 0, 64);
							memcpy(boundary, b+9, strlen(b) - 9);
							req_parse_multi_part(request, boundary);
						}
					}
				}
					
				state = 1;
				break;
		}
		
		if (write) {
			/* 防止 temp[512] 栈溢出 */
			if (i < (int)(sizeof(temp) - 1)) {
				temp[i] = *p;
				i++;
			}
		} else {
			i=0;
			memset(temp, 0, sizeof(temp));
		}
		p ++;

		if(state == 1)
			break;
	}
	
	if(state == 10){
		printf("[Server: Info] connection break \n");
	}

	/* 解析 Accept-Encoding 头，确定是否支持 gzip */
	{
		char *enc = (char *)hm_get(request->params, "Accept-Encoding");
		request->accept_gzip = gzip_accepted(enc);
	}

	
#ifdef REQUEST_DEBUG 
	printf("--------------------REQUEST-DEBUG--------------------\n");
	printf("----STATE: %d  p_int: %d  q_int: %d----\n", state, p_int, q_int);
	printf("%s\n", request->method);
	printf("%s\n", request->path);
	printf("%s\n", request->protocol);
	printf("%s\n", request->version);
	printf("length: %d\nBody: %#x\n", request->body.length, &(request->body.body) );
	printf("--------------------REQUEST-DEBUG--------------------\n");
#endif
	
}


/* 从 Cookie 中提取会话 ID（固定 10 字节） */
void req_get_session_str(const request_t *req, char session_str[]) /* 输出参数 */
{
    char *data = hm_get(req->params, "Cookie");
    if (!data) return;
    string_view cookie = sv_from_cstr(data);
    size_t pos = sv_find(cookie, SV("dmfsession="));
    if (pos == SV_NPOS) return;
    /* sv_find 保证 pos + 11 <= cookie.len */
    string_view val = sv_remove_prefix(sv_slice(cookie, pos, cookie.len), 11);
    if (val.len >= 10) {
        memcpy(session_str, val.data, 10);
        session_str[10] = '\0';
    }
}


/* 从请求头中提取 WebSocket 握手 Key */
void req_get_ws_key(const request_t* req, char ws_key[]) /* 输出参数 */
{
	char* data = hm_get(req->params, "Sec-WebSocket-Key");
	if( data != NULL ) {
		strcpy(ws_key, data);
	}

}


/* 读取指定请求头字段的值 */
void req_get_param(const request_t *req, char* key, char data[]) /* 输出参数 */
{
	char* data1 = hm_get(req->params, key);
	if( data1 != NULL ) {
		strcpy(data, data1);
	}

}


/* 读取指定 query 参数的值 */
void req_get_query(const request_t *req, char* key, char data[]) /* 输出参数 */
{
	char* data1 = hm_get(req->query, key);
	if( data1 != NULL ) {
		strcpy(data, data1);
	}

}


/* hashmap 遍历回调：释放 key 和 value */
static bool free_hm_kv(const void *key, void *value, void *udata)
{
	(void)udata;
	free((void *)key);
	free(value);
	return true;
}


/* 读取路由动态参数（如 /user/:id 中的 id） */
void req_get_route_param(const request_t *req, char *key, char data[])
{
	if (!req || !req->route_params || !key || !data) return;
	char *val = (char *)hm_get(req->route_params, key);
	if (val) strcpy(data, val);
}


/* 判断当前连接是否应保持长连接 */
int req_should_keep_alive(const request_t *req)
{
    char conn[64] = {0};
    req_get_param(req, "Connection", conn);
    if (_stricmp(conn, "close") == 0) return 0;
    if (strcmp(req->version, "1.0") == 0)
        return (_stricmp(conn, "keep-alive") == 0);
    return 1;  /* HTTP/1.1 默认 keep-alive */
}


/* 释放 request_t 中所有动态分配的内存 */
void req_free(request_t *req) 
{

	hm_foreach(req->query, free_hm_kv, NULL);
	hm_free(req->query);
	hm_foreach(req->params, free_hm_kv, NULL);
	hm_free(req->params);

	if (req->route_params) {
		hm_foreach(req->route_params, free_hm_kv, NULL);
		hm_free(req->route_params);
		req->route_params = NULL;
	}

	free(req->body.body);
	
	int i=0;
	
	for( ; i <= req->multi_part_num; i++) {
		if(!req->multi[i]) continue;  /* 防止 NULL 解引用 */
		free(req->multi[i]->data);
		free(req->multi[i]);
	}
}
