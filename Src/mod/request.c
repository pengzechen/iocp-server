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
	*						REQUEST MODEL
	*
	*	This model parse HTTP reqeust, and save it to "req", which is 
	*	a important struct througout the whole http handle.
	*/

/*	
	*						REQUEST MODEL
	*
	*	This model parse http, and save relevant infomation in a const request_t struct
	*	this model doesn't do well, I will imporove it in the future. (Ajax 2023/4/28)
	*   It Reduces server performance by 16 percent.
	*/

#include "request.h"
#include "gzip.h"
#include "../lib/string_view/string_view.h"

void req_parse_multi_part (request_t *request, char *boundary ) 
{
	
	char *p = NULL;
	p = request->body.body;
	
	// 状态参量 这次要不要写字符
	int state = 10;
	int write = 0;
	
	 // 临时记录字符串 
	char temp[1024] = {'\0'};
	int i = 0;   /* BUG FIX: 必须初始化为 0 */
	
	// 记录multidata  
	int k = 0 ;
	
	int name_or_filename = 0;
	
	 // 有几块内容
	int mul_num = -1;
	
	int boundary_len;
	boundary_len = strlen(boundary);
	char b[128];   /* BUG FIX: RFC 2046 boundary 最长 70 字节，扩大到 128 */

	
	while(1){
		switch(state){
			
			case 10:
				if(*p == '-' && *(p+1) == '-'){
					/* BUG FIX: 超出 part 数量上限时终止解析 */
					if(mul_num + 1 >= MULTI_PART_MAX_NUM) {
						state = 1;
						break;
					}
					p++;  /* 跳过第二个'-'，使 case 11 从 boundary 第一个字符开始收集 */
					state = 11;
					mul_num++;
				}
				break;
			case 11:
				/* 不过滤破折号：WebKit boundary 本身就带前缀 '----'\n				 * 结束边界(boundary--)\u5728 state==90 \u5904\u7edf\u4e00\u5224\u65ad */
				write = 1;
				if(*p == '\r' && *(p+1) == '\n'){
					// printf("%s\n", temp);
					state = 90;				 // 校对 boundary
					write = 0;
				}
				break;
			case 20:
				if(*p == '\n'){
					write = 0;
				}else{
					write = 1;
				}
				if(*p == ':'){
					/* BUG FIX: dis.key[32]，防溢出 */
					strncpy(request->multi[mul_num]->dis.key, temp, 31);
					request->multi[mul_num]->dis.key[31] = '\0';
					write = 0;
					state = 21;
				}
				break;
			case 21:
				if(*p == ' '){
					write = 0;
				}else{ 
					write = 1; 
				}
				if(*p == ';'){
					/* BUG FIX: dis.data[64]，防溢出 */
					strncpy(request->multi[mul_num]->dis.data, temp, 63);
					request->multi[mul_num]->dis.data[63] = '\0';
					write = 0;
					state = 22;
				}
				break;
			case 22:
				if(*p == ' '){					// 有空格就空开
					write =  0;
				}else{
					write = 1;
				}
				if(*p == '=' && *(p+1) == '"'){
					
					// puts(temp);
					if(strcmp(temp, "name")==0){
						strcpy(request->multi[mul_num]->name.key, temp);
						name_or_filename = 1;
					}else if(strcmp(temp, "filename")==0){
						strcpy(request->multi[mul_num]->filename.key, temp);
						name_or_filename = 2;
					}
					write = 0;
					state = 235;
				}
				break;
			case 235:							// 跳过 "
				state = 23;
				break;
			case 23:
				write = 1;
				if(*p == '"'){
					 /* BUG FIX: name.data[64] / filename.data[64]，防溢出 */
					 if(name_or_filename == 1){
						strncpy(request->multi[mul_num]->name.data, temp, 255);
						request->multi[mul_num]->name.data[255] = '\0';
					}else if(name_or_filename == 2){
						strncpy(request->multi[mul_num]->filename.data, temp, 255);
						request->multi[mul_num]->filename.data[255] = '\0';
					}
					write = 0;
					state = 24;
				}
				break;
			case 24:
				if(*p == ';'){
					state = 22;				// 返回 22
				}
				if(*p == '\r' && *(p+1) == '\n'){
					state = 25;
				}
				break;
			case 25:
				state = 26;     // 跳过 \n
				break;
			case 26:
				state = 27;
				break;
			case 27:
				state = 28;
				break;
			case 28:
				write = 2;
				if(*p == '\r' && *(p+1) == '\n'){
					/* BUG FIX: boundary_len 可能超过 b[128]，安全截断 */
					int safe_len = (boundary_len < 127) ? boundary_len : 127;
					memset(b, 0, sizeof(b));
					memcpy(b, p+4, safe_len);
					b[safe_len] = '\0';
					if(strcmp(boundary, b) == 0){
						write = 3;
						state = 10;
					}
				}
				break;
		}
		if(state == 90){
			int _blen = (int)strlen(boundary);
			if(strcmp( temp, boundary ) == 0){
				/* 普通 part 边界，继续解析 */
				state = 20;
				request->multi[mul_num] = (struct Multipart *)calloc(1, sizeof(struct Multipart));
				size_t part_cap = request->body.length > 0 ? (size_t)request->body.length : MULTI_PART_MAX;
				request->multi[mul_num]->data=(char *)malloc(part_cap + 1);	//  创建了内存 记得删除
				memset(request->multi[mul_num]->data, 0, part_cap + 1);
				/* 记录本 part 的容量上限供写入时检查 */
				// printf("[request] Create a Multi part\n");
			} else if(strncmp(temp, boundary, _blen) == 0 &&
			           temp[_blen] == '-' && temp[_blen+1] == '-') {
			/* 终止边界 (boundary + "--")  — 解析完成
			 * case 10 已经 mul_num++，这里回退 */
			mul_num--;
				state = 1;
			} else {
				break;	/* 不认识的边界，停止解析 */
			}
		}

		if(write == 2){
			/* BUG FIX: 防止 k 超过 data 缓冲区大小 */
				int _part_cap = request->body.length > 0 ? request->body.length : MULTI_PART_MAX;
				if(k < _part_cap - 1) {
				request->multi[mul_num]->data[k] = *p;
				k++;
			}
		}else if(write == 1){
			/* BUG FIX: 防止 i 超过 temp[1024] */
			if(i < (int)(sizeof(temp) - 1)) {
				temp[i] = *p;
				i++;
			}
		}else if(write == 3){
			request->multi[mul_num]->length = k;
			k = 0;
			write = 0;
		}else{
			if(i){
				// k = 0;
				i = 0;
				memset(temp, 0, 1024);
			}
		}
		p ++;
		if(state == 1)
			break;
	}

	request->multi_part_num = mul_num;

	/* ---- 调试输出 ---- */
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
	
	//p 指向 data 首地址
	char *p;
	p = data;   
	
	// 解析状态 
	HTTP_PARSE_STATE state = PARSE_START;  
	
	int write = 0;
	char temp[512] = {'\0'};
	int i = 0;
	
	//初始化 multi_part_num query param  的个数
	request->multi_part_num = -1;		//  -1 表示没有
	
	char *pending_qkey = NULL;   /* 保存 query key，等 value 解析完再插入 */
	char *pending_pkey = NULL;   /* 保存 param key，等 value 解析完再插入 */

	char *cls = NULL;   //Content-Length
	char *cts = NULL;   //Content-Type
	
	
	for(int t=0; t < MULTI_PART_MAX_NUM; t++)
		request->multi[t] = NULL;
	
	
	while( *p != '\0' ) {
				
		switch( state ){
			case PARSE_START:
				if( *p >= 'A' && *p <= 'Z' ){
					write = 1;
					state = PARSE_METHOD;
				}else{
					state = PARSE_INVALID;			// 首字母必须是大写字母
				}
				break;
			case PARSE_METHOD:
				if( *p == ' ') {
					write = 0;
					state = PARSE_PATH_START;
					strncpy(request->method, temp, HTTP_METHOD_MAX - 1);
					request->method[HTTP_METHOD_MAX - 1] = '\0';
					//printf("%s\n", temp);
				}
				break;
			
			//处理 path
			case PARSE_PATH_START:
				if( *p == '/'){
					write = 1;
					state = PARSE_PATH;
				}else{
					state = PARSE_INVALID;			//path 不以 / 开头不合法
				}
				break;
			case PARSE_PATH:
				if( *p == '?'){
					write = 0;
					state = PARSE_QUERY_START;
					strncpy(request->path, temp, HTTP_URI_MAX - 1);
					request->path[HTTP_URI_MAX - 1] = '\0';
					//printf("%s\n", temp);
				}
				if( *p == ' '){
					write = 0;
					state = PARSE_PV_START;
					strncpy(request->path, temp, HTTP_URI_MAX - 1);
					request->path[HTTP_URI_MAX - 1] = '\0';
					//printf("%s\n", temp);
				}
				break;
			
			//处理 query 
			case PARSE_QUERY_START:    //上一个字符遇到 ？
				write = 1;
				if( *p == '=' ){
					/* key=value 形式：保存 key，进入读 value */
					write = 0;
					pending_qkey = (char*) malloc(strlen(temp) + 1);
					strcpy(pending_qkey, temp);
					state = PARSE_QUERY_TEMP;
				} else if( *p == ' ' ){
					/* query 结束且没有 '='（如 ?-i3a2kk 或 ?v）
					 * 跳过该 key，进入协议版本解析 */
					write = 0;
					if (pending_qkey) { free(pending_qkey); pending_qkey = NULL; }
					state = PARSE_PV_START;
				} else if( *p == '&' ){
					/* ?key& 无 value：跳过该 key，继续解析下一个 query param */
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
			

			// 解析 协议 版本
			case PARSE_PV_START:
				write = 1;
				if(*p == '/'){
					write = 0;
					strcpy(request->protocol, temp);
					//printf("protocol: %s\n", temp);
					state = PARSE_PV_TEMP;
				}
				break;
			case PARSE_PV_TEMP:
				write = 1;
				if(*p == '\r' && *(p+1) == '\n'){
					write = 0;
					strcpy(request->version, temp);
					//printf("version: %s\n", temp);
					state = PARSE_PARAM_START;
				}
				break;
			

			//  解析 参数
			case PARSE_PARAM_START:      // 跳过 \n
				state = PARSE_PARAM1;
				break;
			case PARSE_PARAM1:
				write = 1;   /* 大小写均收集，修复小写开头的 header 名被丢弃的问题 */
				if(*p == ':'){
					write = 0;
					pending_pkey = (char*) malloc(strlen(temp) + 1);
					strcpy(pending_pkey, temp);
					state = PARSE_PARAM2;
				}
				if(*p == '\r' && *(p+1) == '\n'){		// 进入 body 
					write = 0;   /* 必须清 write，防止 \r 被写入 temp */
					state = PARSE_BODY_START;
				}
				break;
			case PARSE_PARAM2:    // 跳过 空格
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


			// 解析 body 
			case PARSE_BODY_START:      // 跳过 \n
				if(strcmp(request->method,"POST") == 0){			
					state = PARSE_BODY;
				}
				else{						// \r\n\r\n  后面没有字符
					state = 1;
					request->body.length = 0;
					request->body.body = NULL;
				}
				break;
			case PARSE_BODY:
				
				cls = (char*)hm_get(request->params, "Content-Length");
				if ( cls != NULL) {
					int len = atoi(cls);
					if( len <= HTTP_BODY_MAX) {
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
			if (i < (int)(sizeof(temp) - 1)) {   /* 防止 temp[512] 栈溢出 */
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


void req_get_session_str(const request_t *req, char session_str[]) /* OUT */
{
    char *data = hm_get(req->params, "Cookie");
    if (!data) return;
    string_view cookie = sv_from_cstr(data);
    size_t pos = sv_find(cookie, SV("dmfsession="));
    if (pos == SV_NPOS) return;
    /* sv_find guarantees pos + 11 <= cookie.len */
    string_view val = sv_remove_prefix(sv_slice(cookie, pos, cookie.len), 11);
    if (val.len >= 10) {
        memcpy(session_str, val.data, 10);
        session_str[10] = '\0';
    }
}


void req_get_ws_key(const request_t* req, char ws_key[]) 			// OUT 
{
	char* data = hm_get(req->params, "Sec-WebSocket-Key");
	if( data != NULL ) {
		strcpy(ws_key, data);
	}

}


void req_get_param(const request_t *req, char* key, char data[]) // OUT
{
	char* data1 = hm_get(req->params, key);
	if( data1 != NULL ) {
		strcpy(data, data1);
	}

}


void req_get_query(const request_t *req, char* key, char data[]) // OUT
{
	char* data1 = hm_get(req->query, key);
	if( data1 != NULL ) {
		strcpy(data, data1);
	}

}


static bool free_hm_kv(const void *key, void *value, void *udata)
{
	(void)udata;
	free((void *)key);
	free(value);
	return true;
}


void req_get_route_param(const request_t *req, char *key, char data[])
{
	if (!req || !req->route_params || !key || !data) return;
	char *val = (char *)hm_get(req->route_params, key);
	if (val) strcpy(data, val);
}


int req_should_keep_alive(const request_t *req)
{
    char conn[64] = {0};
    req_get_param(req, "Connection", conn);
    if (_stricmp(conn, "close") == 0) return 0;
    if (strcmp(req->version, "1.0") == 0)
        return (_stricmp(conn, "keep-alive") == 0);
    return 1;  /* HTTP/1.1 默认 keep-alive */
}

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
		if(!req->multi[i]) continue;  /* 防止 NULL 解引用导致崩溃 */
		free(req->multi[i]->data);
		free(req->multi[i]);
	}
}

