/* LibUVPlugin.c - Isolated libuv 1.50.0 event-loop plugin for Pharo VM.
 *
 * Architecture (strictly isolated — does NOT touch core aioPoll):
 *   - Dedicated background uv_run thread owning its own uv_loop_t.
 *   - VM thread submits commands via a mutex-guarded queue + uv_async_send.
 *   - Loop thread posts completions into a mutex-guarded ring buffer and
 *     signals ONE external Smalltalk semaphore (signalSemaphoreWithIndex).
 *   - Unlocks cross-platform uv_spawn subprocesses, uv_fs_event watchers,
 *     async FS (stat/scandir/read/write), async DNS (uv_getaddrinfo), timers,
 *     and Unix domain sockets / Windows named pipes (uv_pipe_t).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"
#include "uv.h"

#define UVP_PROTOCOL_VERSION 1
#define UVP_RING_CAP         4096U
#define UVP_MAX_HANDLES      1024U
#define UVP_MAX_ARGS         256U

enum {
	UVP_EV_TIMER          = 1,
	UVP_EV_PROCESS_EXIT   = 2,
	UVP_EV_PIPE_DATA      = 3,
	UVP_EV_FS_EVENT       = 4,
	UVP_EV_FS_STAT        = 5,
	UVP_EV_FS_SCANDIR     = 6,
	UVP_EV_FS_READ        = 7,
	UVP_EV_FS_WRITE       = 8,
	UVP_EV_DNS_RESULT     = 9,
	UVP_EV_PIPE_CONNECT   = 10,
	UVP_EV_PIPE_ACCEPT    = 11,
	UVP_EV_HANDLE_CLOSED  = 12,
	UVP_EV_PROCESS_STDOUT = 13,
	UVP_EV_PROCESS_STDERR = 14
};

enum {
	UVP_CMD_SHUTDOWN = 1,
	UVP_CMD_TIMER_START,
	UVP_CMD_CLOSE_HANDLE,
	UVP_CMD_SPAWN,
	UVP_CMD_PROCESS_KILL,
	UVP_CMD_FS_EVENT_START,
	UVP_CMD_FS_STAT,
	UVP_CMD_FS_SCANDIR,
	UVP_CMD_FS_READ_FILE,
	UVP_CMD_FS_WRITE_FILE,
	UVP_CMD_GETADDRINFO,
	UVP_CMD_PIPE_LISTEN,
	UVP_CMD_PIPE_CONNECT,
	UVP_CMD_PIPE_WRITE
};

enum {
	UVP_H_NONE = 0,
	UVP_H_TIMER,
	UVP_H_PROCESS,
	UVP_H_FS_EVENT,
	UVP_H_PIPE_SERVER,
	UVP_H_PIPE_CLIENT
};

typedef struct UVPCompletion {
	int64_t  handle_id;
	int32_t  kind;
	int32_t  status;
	int64_t  aux;
	char    *data;
	size_t   data_len;
} UVPCompletion;

typedef struct UVPCommand {
	struct UVPCommand *next;
	int      type;
	int64_t  handle_id;
	int64_t  arg1;
	int64_t  arg2;
	char    *str1;
	char    *str2;
	char    *bytes;
	size_t   bytes_len;
	char   **str_array1;
	size_t   str_array1_len;
	char   **str_array2;
	size_t   str_array2_len;
} UVPCommand;

typedef struct UVPHandleEntry {
	int      in_use;
	int      kind;
	int      closing;
	int64_t  id;
	uv_handle_t *uv_h;
	/* For UVP_H_PROCESS: child stdout/stderr pipes */
	uv_pipe_t *out_pipe;
	uv_pipe_t *err_pipe;
} UVPHandleEntry;

typedef struct UVPProcPipeTag {
	int64_t proc_id;
	int     is_stderr;
} UVPProcPipeTag;

typedef struct UVPFileWorkReq {
	uv_work_t req;
	int64_t   handle_id;
	int       is_write;
	char     *path;
	char     *buf;
	size_t    len;
	size_t    max_bytes;
	int32_t   status;
} UVPFileWorkReq;

typedef struct UVPDnsReq {
	uv_getaddrinfo_t req;
	int64_t          handle_id;
} UVPDnsReq;

typedef struct UVPFsReq {
	uv_fs_t req;
	int64_t handle_id;
	int     ev_kind;
} UVPFsReq;

typedef struct UVPWriteReq {
	uv_write_t req;
	char      *buf;
} UVPWriteReq;

typedef struct UVPConnectReq {
	uv_connect_t req;
	int64_t      handle_id;
} UVPConnectReq;

static struct VirtualMachine *interpreterProxy = NULL;
static const char *moduleName = "LibUVPlugin (e)";

static uv_mutex_t  g_state_mutex;
static int         g_mutex_ready = 0;
static int         g_running = 0;
static int         g_shutdown_requested = 0;
static int         g_sema_index = 0;
static int64_t     g_next_handle_id = 1;
static uint64_t    g_ring_dropped = 0;

static uv_loop_t   g_loop;
static uv_async_t  g_wake_async;
static uv_thread_t g_uv_thread;

static UVPCommand *g_cmd_head = NULL;
static UVPCommand *g_cmd_tail = NULL;

static UVPCompletion g_ring[UVP_RING_CAP];
static uint32_t      g_ring_head = 0U;
static uint32_t      g_ring_tail = 0U;
static uint32_t      g_ring_count = 0U;

/* Owned exclusively by the libuv loop thread: */
static UVPHandleEntry g_handles[UVP_MAX_HANDLES];

static char *
dupStrN(const char *s, size_t n)
{
	char *out = (char *)malloc(n + 1U);
	if (!out) return NULL;
	if (n > 0) memcpy(out, s, n);
	out[n] = '\0';
	return out;
}

static void
freeStrArray(char **arr, size_t n)
{
	if (!arr) return;
	for (size_t i = 0; i < n; i++) {
		free(arr[i]);
	}
	free(arr);
}

static void
freeCommand(UVPCommand *cmd)
{
	if (!cmd) return;
	free(cmd->str1);
	free(cmd->str2);
	free(cmd->bytes);
	freeStrArray(cmd->str_array1, cmd->str_array1_len);
	freeStrArray(cmd->str_array2, cmd->str_array2_len);
	free(cmd);
}

static void
postCompletion(int64_t handle_id, int32_t kind, int32_t status, int64_t aux,
               char *ownedData, size_t dataLen)
{
	int semaToSignal = 0;
	uv_mutex_lock(&g_state_mutex);
	if (g_ring_count < UVP_RING_CAP - 1U) {
		UVPCompletion *slot = &g_ring[g_ring_tail];
		slot->handle_id = handle_id;
		slot->kind      = kind;
		slot->status    = status;
		slot->aux       = aux;
		slot->data      = ownedData;
		slot->data_len  = dataLen;
		g_ring_tail = (g_ring_tail + 1U) % UVP_RING_CAP;
		g_ring_count++;
		semaToSignal = g_sema_index;
	} else {
		free(ownedData);
		g_ring_dropped++;
		/* Reserve final slot to notify Smalltalk of ring overflow once */
		if (g_ring_count == UVP_RING_CAP - 1U) {
			UVPCompletion *slot = &g_ring[g_ring_tail];
			slot->handle_id = 0;
			slot->kind      = 99; /* UVP_EV_OVERFLOW */
			slot->status    = UV_ENOBUFS;
			slot->aux       = (int64_t)g_ring_dropped;
			slot->data      = NULL;
			slot->data_len  = 0;
			g_ring_tail = (g_ring_tail + 1U) % UVP_RING_CAP;
			g_ring_count++;
			semaToSignal = g_sema_index;
		}
	}
	uv_mutex_unlock(&g_state_mutex);

	if (semaToSignal > 0 && interpreterProxy) {
		interpreterProxy->signalSemaphoreWithIndex(semaToSignal);
	}
}

static UVPHandleEntry *
allocHandleEntry(int64_t id, int kind, uv_handle_t *h)
{
	for (uint32_t i = 0U; i < UVP_MAX_HANDLES; i++) {
		if (!g_handles[i].in_use) {
			memset(&g_handles[i], 0, sizeof(g_handles[i]));
			g_handles[i].in_use = 1;
			g_handles[i].kind   = kind;
			g_handles[i].id     = id;
			g_handles[i].uv_h   = h;
			return &g_handles[i];
		}
	}
	return NULL;
}

static UVPHandleEntry *
findHandleEntry(int64_t id)
{
	for (uint32_t i = 0U; i < UVP_MAX_HANDLES; i++) {
		if (g_handles[i].in_use && g_handles[i].id == id) {
			return &g_handles[i];
		}
	}
	return NULL;
}

static void
onGenericHandleClosed(uv_handle_t *h)
{
	int64_t id = (int64_t)(intptr_t)h->data;
	UVPHandleEntry *e = findHandleEntry(id);
	if (e && e->uv_h == h) {
		e->in_use = 0;
		e->uv_h = NULL;
	}
	free(h);
	if (id > 0) {
		postCompletion(id, UVP_EV_HANDLE_CLOSED, 0, 0, NULL, 0);
	}
}

static void
onProcChildPipeClosed(uv_handle_t *h)
{
	free(h->data);
	free(h);
}

static void
onTimerCb(uv_timer_t *t)
{
	int64_t id = (int64_t)(intptr_t)t->data;
	postCompletion(id, UVP_EV_TIMER, 0, 0, NULL, 0);
}

static void
onAllocBuf(uv_handle_t *h, size_t suggested, uv_buf_t *buf)
{
	(void)h;
	size_t sz = suggested > 65536U ? 65536U : (suggested ? suggested : 4096U);
	buf->base = (char *)malloc(sz);
	buf->len  = buf->base ? (unsigned int)sz : 0U;
}

static void
onPipeReadCb(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf)
{
	int64_t id = (int64_t)(intptr_t)stream->data;
	if (nread > 0) {
		char *copy = dupStrN(buf->base, (size_t)nread);
		free(buf->base);
		postCompletion(id, UVP_EV_PIPE_DATA, (int32_t)nread, 0, copy, copy ? (size_t)nread : 0);
	} else {
		free(buf->base);
		if (nread < 0) {
			uv_read_stop(stream);
			postCompletion(id, UVP_EV_PIPE_DATA, (int32_t)nread, 0, NULL, 0);
		}
	}
}

static void
onProcPipeReadCb(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf)
{
	UVPProcPipeTag *tag = (UVPProcPipeTag *)stream->data;
	int32_t evKind = tag->is_stderr ? UVP_EV_PROCESS_STDERR : UVP_EV_PROCESS_STDOUT;
	if (nread > 0) {
		char *copy = dupStrN(buf->base, (size_t)nread);
		free(buf->base);
		postCompletion(tag->proc_id, evKind, (int32_t)nread, 0, copy, copy ? (size_t)nread : 0);
	} else {
		free(buf->base);
		if (nread < 0) {
			uv_read_stop(stream);
			postCompletion(tag->proc_id, evKind, (int32_t)nread, 0, NULL, 0);
			UVPHandleEntry *e = findHandleEntry(tag->proc_id);
			if (e) {
				if (tag->is_stderr && e->err_pipe == (uv_pipe_t *)stream) e->err_pipe = NULL;
				if (!tag->is_stderr && e->out_pipe == (uv_pipe_t *)stream) e->out_pipe = NULL;
			}
			if (!uv_is_closing((uv_handle_t *)stream)) {
				uv_close((uv_handle_t *)stream, onProcChildPipeClosed);
			}
		}
	}
}

static void
onProcessExitCb(uv_process_t *proc, int64_t exitStatus, int termSignal)
{
	int64_t id = (int64_t)(intptr_t)proc->data;
	postCompletion(id, UVP_EV_PROCESS_EXIT, (int32_t)exitStatus, (int64_t)termSignal, NULL, 0);
	if (!uv_is_closing((uv_handle_t *)proc)) {
		uv_close((uv_handle_t *)proc, onGenericHandleClosed);
	}
}

static void
onFsEventCb(uv_fs_event_t *handle, const char *filename, int events, int status)
{
	int64_t id = (int64_t)(intptr_t)handle->data;
	char *nameCopy = filename ? dupStrN(filename, strlen(filename)) : NULL;
	size_t nameLen = nameCopy ? strlen(nameCopy) : 0U;
	postCompletion(id, UVP_EV_FS_EVENT, status < 0 ? (int32_t)status : (int32_t)events,
	               (int64_t)status, nameCopy, nameLen);
}

static void
onFsStatCb(uv_fs_t *req)
{
	UVPFsReq *r = (UVPFsReq *)req;
	if (req->result < 0) {
		postCompletion(r->handle_id, UVP_EV_FS_STAT, (int32_t)req->result, 0, NULL, 0);
	} else {
		char buf[128];
		int isDir  = (req->statbuf.st_mode & S_IFMT) == S_IFDIR ? 1 : 0;
		int isFile = (req->statbuf.st_mode & S_IFMT) == S_IFREG ? 1 : 0;
		int n = snprintf(buf, sizeof(buf), "%llu %llu %lld %d %d",
			(unsigned long long)req->statbuf.st_size,
			(unsigned long long)req->statbuf.st_mode,
			(long long)req->statbuf.st_mtim.tv_sec,
			isDir, isFile);
		char *copy = (n > 0) ? dupStrN(buf, (size_t)n) : NULL;
		postCompletion(r->handle_id, UVP_EV_FS_STAT, 0, (int64_t)req->statbuf.st_size,
		               copy, copy ? (size_t)n : 0U);
	}
	uv_fs_req_cleanup(req);
	free(r);
}

static void
onFsScandirCb(uv_fs_t *req)
{
	UVPFsReq *r = (UVPFsReq *)req;
	if (req->result < 0) {
		postCompletion(r->handle_id, UVP_EV_FS_SCANDIR, (int32_t)req->result, 0, NULL, 0);
	} else {
		size_t cap = 512U, len = 0U;
		char *out = (char *)malloc(cap);
		int32_t count = 0;
		uv_dirent_t ent;
		while (out && uv_fs_scandir_next(req, &ent) != UV_EOF) {
			size_t nlen = strlen(ent.name);
			if (len + nlen + 2U > cap) {
				size_t ncap = (cap * 2U) + nlen + 16U;
				char *nb = (char *)realloc(out, ncap);
				if (!nb) { free(out); out = NULL; break; }
				out = nb; cap = ncap;
			}
			memcpy(out + len, ent.name, nlen);
			len += nlen;
			out[len++] = '\n';
			count++;
		}
		postCompletion(r->handle_id, UVP_EV_FS_SCANDIR, count, 0, out, len);
	}
	uv_fs_req_cleanup(req);
	free(r);
}

static void
onFileWorkCb(uv_work_t *req)
{
	UVPFileWorkReq *w = (UVPFileWorkReq *)req;
	if (w->is_write) {
		FILE *f = fopen(w->path, "wb");
		if (!f) {
			w->status = -1;
			return;
		}
		size_t written = w->len > 0 ? fwrite(w->buf, 1, w->len, f) : 0U;
		fclose(f);
		w->status = (written == w->len) ? (int32_t)written : -1;
	} else {
		FILE *f = fopen(w->path, "rb");
		if (!f) {
			w->status = -1;
			return;
		}
		if (fseek(f, 0, SEEK_END) != 0) {
			fclose(f); w->status = -1; return;
		}
		long fsz = ftell(f);
		if (fsz < 0) { fclose(f); w->status = -1; return; }
		rewind(f);
		size_t toRead = (size_t)fsz;
		if (w->max_bytes > 0 && toRead > w->max_bytes) {
			toRead = w->max_bytes;
		}
		char *data = (char *)malloc(toRead > 0 ? toRead : 1U);
		if (!data) { fclose(f); w->status = UV_ENOMEM; return; }
		size_t got = toRead > 0 ? fread(data, 1, toRead, f) : 0U;
		fclose(f);
		w->buf = data;
		w->len = got;
		w->status = (int32_t)got;
	}
}

static void
onFileAfterWorkCb(uv_work_t *req, int status)
{
	UVPFileWorkReq *w = (UVPFileWorkReq *)req;
	if (status < 0) {
		free(w->buf);
		postCompletion(w->handle_id, w->is_write ? UVP_EV_FS_WRITE : UVP_EV_FS_READ,
		               (int32_t)status, 0, NULL, 0);
	} else if (w->is_write) {
		free(w->buf);
		postCompletion(w->handle_id, UVP_EV_FS_WRITE, w->status, (int64_t)w->len, NULL, 0);
	} else {
		postCompletion(w->handle_id, UVP_EV_FS_READ, w->status, (int64_t)w->len, w->buf, w->len);
	}
	free(w->path);
	free(w);
}

static void
onGetAddrInfoCb(uv_getaddrinfo_t *req, int status, struct addrinfo *res)
{
	UVPDnsReq *r = (UVPDnsReq *)req;
	if (status < 0) {
		postCompletion(r->handle_id, UVP_EV_DNS_RESULT, (int32_t)status, 0, NULL, 0);
	} else {
		size_t cap = 256U, len = 0U;
		char *out = (char *)malloc(cap);
		int32_t count = 0;
		for (struct addrinfo *p = res; p && out; p = p->ai_next) {
			char addrStr[INET6_ADDRSTRLEN];
			addrStr[0] = '\0';
			if (p->ai_family == AF_INET) {
				uv_ip4_name((const struct sockaddr_in *)p->ai_addr, addrStr, sizeof(addrStr));
			} else if (p->ai_family == AF_INET6) {
				uv_ip6_name((const struct sockaddr_in6 *)p->ai_addr, addrStr, sizeof(addrStr));
			}
			if (addrStr[0] != '\0') {
				size_t alen = strlen(addrStr);
				if (len + alen + 2U > cap) {
					size_t ncap = cap * 2U + alen + 16U;
					char *nb = (char *)realloc(out, ncap);
					if (!nb) { free(out); out = NULL; break; }
					out = nb; cap = ncap;
				}
				memcpy(out + len, addrStr, alen);
				len += alen;
				out[len++] = '\n';
				count++;
			}
		}
		postCompletion(r->handle_id, UVP_EV_DNS_RESULT, count, 0, out, len);
	}
	uv_freeaddrinfo(res);
	free(r);
}

static void
onPipeConnectCb(uv_connect_t *req, int status)
{
	UVPConnectReq *cr = (UVPConnectReq *)req;
	if (status == 0) {
		uv_read_start(req->handle, onAllocBuf, onPipeReadCb);
	}
	postCompletion(cr->handle_id, UVP_EV_PIPE_CONNECT, (int32_t)status, 0, NULL, 0);
	free(cr);
}

static void
onPipeConnectionCb(uv_stream_t *server, int status)
{
	int64_t serverId = (int64_t)(intptr_t)server->data;
	if (status < 0) {
		postCompletion(serverId, UVP_EV_PIPE_ACCEPT, (int32_t)status, 0, NULL, 0);
		return;
	}
	uv_pipe_t *client = (uv_pipe_t *)calloc(1, sizeof(uv_pipe_t));
	if (!client) return;
	uv_pipe_init(&g_loop, client, 0);
	if (uv_accept(server, (uv_stream_t *)client) == 0) {
		int64_t cid;
		uv_mutex_lock(&g_state_mutex);
		cid = g_next_handle_id++;
		uv_mutex_unlock(&g_state_mutex);
		client->data = (void *)(intptr_t)cid;
		if (allocHandleEntry(cid, UVP_H_PIPE_CLIENT, (uv_handle_t *)client)) {
			uv_read_start((uv_stream_t *)client, onAllocBuf, onPipeReadCb);
			postCompletion(serverId, UVP_EV_PIPE_ACCEPT, 0, cid, NULL, 0);
			return;
		}
	}
	uv_close((uv_handle_t *)client, onGenericHandleClosed);
}

static void
onPipeWriteCb(uv_write_t *req, int status)
{
	(void)status;
	UVPWriteReq *wr = (UVPWriteReq *)req;
	free(wr->buf);
	free(wr);
}

static void
closeAllOnWalk(uv_handle_t *h, void *arg)
{
	(void)arg;
	if (h == (uv_handle_t *)&g_wake_async) {
		if (!uv_is_closing(h)) uv_close(h, NULL);
		return;
	}
	if (!uv_is_closing(h)) {
		if (h->type == UV_NAMED_PIPE && h->data) {
			/* Check if it is a tracked handle or a child process pipe */
			int64_t id = (int64_t)(intptr_t)h->data;
			if (findHandleEntry(id)) {
				uv_close(h, onGenericHandleClosed);
			} else {
				uv_close(h, onProcChildPipeClosed);
			}
		} else {
			uv_close(h, onGenericHandleClosed);
		}
	}
}

static void
executeCommandOnLoop(UVPCommand *cmd)
{
	switch (cmd->type) {
		case UVP_CMD_SHUTDOWN: {
			uv_walk(&g_loop, closeAllOnWalk, NULL);
			uv_stop(&g_loop);
			break;
		}
		case UVP_CMD_TIMER_START: {
			uv_timer_t *t = (uv_timer_t *)calloc(1, sizeof(uv_timer_t));
			if (!t) break;
			uv_timer_init(&g_loop, t);
			t->data = (void *)(intptr_t)cmd->handle_id;
			if (!allocHandleEntry(cmd->handle_id, UVP_H_TIMER, (uv_handle_t *)t)) {
				uv_close((uv_handle_t *)t, onGenericHandleClosed);
				break;
			}
			uv_timer_start(t, onTimerCb, (uint64_t)cmd->arg1, (uint64_t)cmd->arg2);
			break;
		}
		case UVP_CMD_CLOSE_HANDLE: {
			UVPHandleEntry *e = findHandleEntry(cmd->handle_id);
			if (e && e->uv_h && !e->closing) {
				e->closing = 1;
				if (e->out_pipe && !uv_is_closing((uv_handle_t *)e->out_pipe)) {
					uv_close((uv_handle_t *)e->out_pipe, onProcChildPipeClosed);
					e->out_pipe = NULL;
				}
				if (e->err_pipe && !uv_is_closing((uv_handle_t *)e->err_pipe)) {
					uv_close((uv_handle_t *)e->err_pipe, onProcChildPipeClosed);
					e->err_pipe = NULL;
				}
				if (!uv_is_closing(e->uv_h)) {
					uv_close(e->uv_h, onGenericHandleClosed);
				}
			}
			break;
		}
		case UVP_CMD_SPAWN: {
			uv_process_t *proc = (uv_process_t *)calloc(1, sizeof(uv_process_t));
			uv_pipe_t *outPipe = (uv_pipe_t *)calloc(1, sizeof(uv_pipe_t));
			uv_pipe_t *errPipe = (uv_pipe_t *)calloc(1, sizeof(uv_pipe_t));
			UVPProcPipeTag *outTag = (UVPProcPipeTag *)calloc(1, sizeof(UVPProcPipeTag));
			UVPProcPipeTag *errTag = (UVPProcPipeTag *)calloc(1, sizeof(UVPProcPipeTag));
			if (!proc || !outPipe || !errPipe || !outTag || !errTag) {
				free(proc); free(outPipe); free(errPipe); free(outTag); free(errTag);
				postCompletion(cmd->handle_id, UVP_EV_PROCESS_EXIT, UV_ENOMEM, 0, NULL, 0);
				break;
			}
			uv_pipe_init(&g_loop, outPipe, 0);
			uv_pipe_init(&g_loop, errPipe, 0);
			outTag->proc_id = cmd->handle_id; outTag->is_stderr = 0;
			errTag->proc_id = cmd->handle_id; errTag->is_stderr = 1;
			outPipe->data = outTag;
			errPipe->data = errTag;

			uv_stdio_container_t stdio[3];
			memset(stdio, 0, sizeof(stdio));
			stdio[0].flags = UV_IGNORE;
			stdio[1].flags = (uv_stdio_flags)(UV_CREATE_PIPE | UV_WRITABLE_PIPE);
			stdio[1].data.stream = (uv_stream_t *)outPipe;
			stdio[2].flags = (uv_stdio_flags)(UV_CREATE_PIPE | UV_WRITABLE_PIPE);
			stdio[2].data.stream = (uv_stream_t *)errPipe;

			uv_process_options_t opts;
			memset(&opts, 0, sizeof(opts));
			opts.exit_cb = onProcessExitCb;
			opts.file = cmd->str1;
			opts.args = cmd->str_array1;
			opts.cwd  = cmd->str2;
			opts.env  = cmd->str_array2;
			opts.stdio_count = 3;
			opts.stdio = stdio;

			proc->data = (void *)(intptr_t)cmd->handle_id;
			int rc = uv_spawn(&g_loop, proc, &opts);
			if (rc < 0) {
				uv_close((uv_handle_t *)outPipe, onProcChildPipeClosed);
				uv_close((uv_handle_t *)errPipe, onProcChildPipeClosed);
				/* uv_spawn registers proc on g_loop before failing; MUST close via uv_close! */
				proc->data = NULL;
				uv_close((uv_handle_t *)proc, onGenericHandleClosed);
				const char *emsg = uv_strerror(rc);
				postCompletion(cmd->handle_id, UVP_EV_PROCESS_EXIT, (int32_t)rc, -1,
				               dupStrN(emsg, strlen(emsg)), strlen(emsg));
			} else {
				UVPHandleEntry *e = allocHandleEntry(cmd->handle_id, UVP_H_PROCESS, (uv_handle_t *)proc);
				if (!e) {
					uv_process_kill(proc, SIGKILL);
					uv_close((uv_handle_t *)outPipe, onProcChildPipeClosed);
					uv_close((uv_handle_t *)errPipe, onProcChildPipeClosed);
					proc->data = NULL;
					uv_close((uv_handle_t *)proc, onGenericHandleClosed);
					postCompletion(cmd->handle_id, UVP_EV_PROCESS_EXIT, UV_ENOMEM, -1, NULL, 0);
					break;
				}
				e->out_pipe = outPipe;
				e->err_pipe = errPipe;
				uv_read_start((uv_stream_t *)outPipe, onAllocBuf, onProcPipeReadCb);
				uv_read_start((uv_stream_t *)errPipe, onAllocBuf, onProcPipeReadCb);
			}
			break;
		}
		case UVP_CMD_PROCESS_KILL: {
			UVPHandleEntry *e = findHandleEntry(cmd->handle_id);
			if (e && e->kind == UVP_H_PROCESS && e->uv_h && !e->closing) {
				uv_process_kill((uv_process_t *)e->uv_h, (int)cmd->arg1);
			}
			break;
		}
		case UVP_CMD_FS_EVENT_START: {
			uv_fs_event_t *fse = (uv_fs_event_t *)calloc(1, sizeof(uv_fs_event_t));
			if (!fse) break;
			uv_fs_event_init(&g_loop, fse);
			fse->data = (void *)(intptr_t)cmd->handle_id;
			int rc = uv_fs_event_start(fse, onFsEventCb, cmd->str1, (unsigned int)cmd->arg1);
			if (rc < 0) {
				fse->data = NULL;
				uv_close((uv_handle_t *)fse, onGenericHandleClosed);
				postCompletion(cmd->handle_id, UVP_EV_FS_EVENT, (int32_t)rc, (int64_t)rc, NULL, 0);
			} else if (!allocHandleEntry(cmd->handle_id, UVP_H_FS_EVENT, (uv_handle_t *)fse)) {
				uv_close((uv_handle_t *)fse, onGenericHandleClosed);
			}
			break;
		}
		case UVP_CMD_FS_STAT: {
			UVPFsReq *r = (UVPFsReq *)calloc(1, sizeof(UVPFsReq));
			if (!r) break;
			r->handle_id = cmd->handle_id;
			r->ev_kind = UVP_EV_FS_STAT;
			int rc = uv_fs_stat(&g_loop, &r->req, cmd->str1, onFsStatCb);
			if (rc < 0) {
				postCompletion(cmd->handle_id, UVP_EV_FS_STAT, (int32_t)rc, 0, NULL, 0);
				free(r);
			}
			break;
		}
		case UVP_CMD_FS_SCANDIR: {
			UVPFsReq *r = (UVPFsReq *)calloc(1, sizeof(UVPFsReq));
			if (!r) break;
			r->handle_id = cmd->handle_id;
			r->ev_kind = UVP_EV_FS_SCANDIR;
			int rc = uv_fs_scandir(&g_loop, &r->req, cmd->str1, 0, onFsScandirCb);
			if (rc < 0) {
				postCompletion(cmd->handle_id, UVP_EV_FS_SCANDIR, (int32_t)rc, 0, NULL, 0);
				free(r);
			}
			break;
		}
		case UVP_CMD_FS_READ_FILE:
		case UVP_CMD_FS_WRITE_FILE: {
			UVPFileWorkReq *w = (UVPFileWorkReq *)calloc(1, sizeof(UVPFileWorkReq));
			if (!w) break;
			w->handle_id = cmd->handle_id;
			w->is_write  = (cmd->type == UVP_CMD_FS_WRITE_FILE);
			w->path      = cmd->str1; cmd->str1 = NULL;
			w->buf       = cmd->bytes; cmd->bytes = NULL;
			w->len       = cmd->bytes_len;
			w->max_bytes = (size_t)cmd->arg1;
			if (uv_queue_work(&g_loop, &w->req, onFileWorkCb, onFileAfterWorkCb) < 0) {
				int isWrite = w->is_write;
				free(w->path); free(w->buf); free(w);
				postCompletion(cmd->handle_id, isWrite ? UVP_EV_FS_WRITE : UVP_EV_FS_READ, -1, 0, NULL, 0);
			}
			break;
		}
		case UVP_CMD_GETADDRINFO: {
			UVPDnsReq *r = (UVPDnsReq *)calloc(1, sizeof(UVPDnsReq));
			if (!r) break;
			r->handle_id = cmd->handle_id;
			struct addrinfo hints;
			memset(&hints, 0, sizeof(hints));
			hints.ai_family = AF_UNSPEC;
			hints.ai_socktype = SOCK_STREAM;
			int rc = uv_getaddrinfo(&g_loop, &r->req, onGetAddrInfoCb, cmd->str1, cmd->str2, &hints);
			if (rc < 0) {
				postCompletion(cmd->handle_id, UVP_EV_DNS_RESULT, (int32_t)rc, 0, NULL, 0);
				free(r);
			}
			break;
		}
		case UVP_CMD_PIPE_LISTEN: {
			uv_pipe_t *srv = (uv_pipe_t *)calloc(1, sizeof(uv_pipe_t));
			if (!srv) break;
			uv_pipe_init(&g_loop, srv, 0);
			srv->data = (void *)(intptr_t)cmd->handle_id;
			int rc = uv_pipe_bind(srv, cmd->str1);
			if (rc == 0) {
				rc = uv_listen((uv_stream_t *)srv, (int)(cmd->arg1 > 0 ? cmd->arg1 : 16), onPipeConnectionCb);
			}
			if (rc < 0) {
				srv->data = NULL;
				uv_close((uv_handle_t *)srv, onGenericHandleClosed);
				postCompletion(cmd->handle_id, UVP_EV_PIPE_ACCEPT, (int32_t)rc, 0, NULL, 0);
			} else if (!allocHandleEntry(cmd->handle_id, UVP_H_PIPE_SERVER, (uv_handle_t *)srv)) {
				uv_close((uv_handle_t *)srv, onGenericHandleClosed);
			}
			break;
		}
		case UVP_CMD_PIPE_CONNECT: {
			uv_pipe_t *cli = (uv_pipe_t *)calloc(1, sizeof(uv_pipe_t));
			UVPConnectReq *cr = (UVPConnectReq *)calloc(1, sizeof(UVPConnectReq));
			if (!cli || !cr) { free(cli); free(cr); break; }
			uv_pipe_init(&g_loop, cli, 0);
			cli->data = (void *)(intptr_t)cmd->handle_id;
			cr->handle_id = cmd->handle_id;
			if (!allocHandleEntry(cmd->handle_id, UVP_H_PIPE_CLIENT, (uv_handle_t *)cli)) {
				free(cr);
				uv_close((uv_handle_t *)cli, onGenericHandleClosed);
				break;
			}
			uv_pipe_connect(&cr->req, cli, cmd->str1, onPipeConnectCb);
			break;
		}
		case UVP_CMD_PIPE_WRITE: {
			UVPHandleEntry *e = findHandleEntry(cmd->handle_id);
			if (e && e->kind == UVP_H_PIPE_CLIENT && e->uv_h && !e->closing && cmd->bytes) {
				UVPWriteReq *wr = (UVPWriteReq *)calloc(1, sizeof(UVPWriteReq));
				if (wr) {
					wr->buf = cmd->bytes; cmd->bytes = NULL;
					uv_buf_t b = uv_buf_init(wr->buf, (unsigned int)cmd->bytes_len);
					if (uv_write(&wr->req, (uv_stream_t *)e->uv_h, &b, 1, onPipeWriteCb) < 0) {
						free(wr->buf);
						free(wr);
					}
				}
			}
			break;
		}
		default:
			break;
	}
}

static void
onWakeAsync(uv_async_t *async)
{
	(void)async;
	for (;;) {
		uv_mutex_lock(&g_state_mutex);
		int shut = g_shutdown_requested;
		UVPCommand *cmd = g_cmd_head;
		if (cmd) {
			g_cmd_head = cmd->next;
			if (!g_cmd_head) g_cmd_tail = NULL;
		}
		uv_mutex_unlock(&g_state_mutex);
		if (cmd) {
			executeCommandOnLoop(cmd);
			freeCommand(cmd);
			continue;
		}
		if (shut) {
			uv_stop(&g_loop);
		}
		break;
	}
}

static void
uvThreadMain(void *arg)
{
	(void)arg;
	uv_run(&g_loop, UV_RUN_DEFAULT);
	/* Finish draining any remaining closing handles cleanly */
	uv_walk(&g_loop, closeAllOnWalk, NULL);
	uv_run(&g_loop, UV_RUN_DEFAULT);
}

static int64_t
enqueueCommand(UVPCommand *cmd, int allocHandleId)
{
	uv_mutex_lock(&g_state_mutex);
	if (!g_running) {
		uv_mutex_unlock(&g_state_mutex);
		freeCommand(cmd);
		return -1;
	}
	if (allocHandleId) {
		cmd->handle_id = g_next_handle_id++;
	}
	int64_t hid = cmd->handle_id;
	cmd->next = NULL;
	if (g_cmd_tail) {
		g_cmd_tail->next = cmd;
		g_cmd_tail = cmd;
	} else {
		g_cmd_head = g_cmd_tail = cmd;
	}
	uv_mutex_unlock(&g_state_mutex);
	uv_async_send(&g_wake_async);
	return hid;
}

static void
stopLoopThread(void)
{
	if (!g_mutex_ready) return;
	uv_mutex_lock(&g_state_mutex);
	if (!g_running) {
		uv_mutex_unlock(&g_state_mutex);
		return;
	}
	g_running = 0;
	g_shutdown_requested = 1;
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (cmd) {
		cmd->type = UVP_CMD_SHUTDOWN;
		if (g_cmd_tail) {
			g_cmd_tail->next = cmd;
			g_cmd_tail = cmd;
		} else {
			g_cmd_head = g_cmd_tail = cmd;
		}
	}
	uv_mutex_unlock(&g_state_mutex);
	uv_async_send(&g_wake_async);
	uv_thread_join(&g_uv_thread);
	uv_loop_close(&g_loop);

	uv_mutex_lock(&g_state_mutex);
	g_shutdown_requested = 0;
	g_ring_dropped = 0;
	while (g_cmd_head) {
		UVPCommand *next = g_cmd_head->next;
		freeCommand(g_cmd_head);
		g_cmd_head = next;
	}
	g_cmd_tail = NULL;
	while (g_ring_count > 0U) {
		free(g_ring[g_ring_head].data);
		g_ring[g_ring_head].data = NULL;
		g_ring_head = (g_ring_head + 1U) % UVP_RING_CAP;
		g_ring_count--;
	}
	memset(g_handles, 0, sizeof(g_handles));
	g_sema_index = 0;
	uv_mutex_unlock(&g_state_mutex);
}

static int
extractCString(sqInt oop, char **outStr)
{
	if (!interpreterProxy->isBytes(oop)) return 0;
	size_t len = (size_t)interpreterProxy->byteSizeOf(oop);
	const char *p = (const char *)interpreterProxy->firstIndexableField(oop);
	if (len > 0 && memchr(p, '\0', len) != NULL) return 0;
	*outStr = dupStrN(p, len);
	return *outStr != NULL;
}

static sqInt
makeByteString(const char *s)
{
	size_t len = strlen(s);
	sqInt oop = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classString(), (sqInt)len);
	if (!oop) return 0;
	if (len > 0) memcpy(interpreterProxy->firstIndexableField(oop), s, len);
	return oop;
}

static sqInt
makeByteArray(const char *data, size_t len)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classByteArray(), (sqInt)len);
	if (!oop) return 0;
	if (len > 0 && data) memcpy(interpreterProxy->firstIndexableField(oop), data, len);
	return oop;
}

EXPORT(const char *)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	sqInt ok = anInterpreter->majorVersion() == VM_PROXY_MAJOR;
	if (!ok) return 0;
	ok = anInterpreter->minorVersion() >= VM_PROXY_MINOR;
	if (ok) interpreterProxy = anInterpreter;
	return ok;
}

EXPORT(sqInt)
initialiseModule(void)
{
	if (!g_mutex_ready) {
		if (uv_mutex_init(&g_state_mutex) != 0) return 0;
		g_mutex_ready = 1;
	}
	return 1;
}

EXPORT(sqInt)
shutdownModule(void)
{
	stopLoopThread();
	return 1;
}

/* 1. primitiveInfo (0 args) -> #(1 'LibUVPlugin' uvVersion isRunning semaIndex pendingCount) */
EXPORT(sqInt)
primitiveInfo(void)
{
	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	int running = 0, sema = 0;
	uint32_t pending = 0;
	if (g_mutex_ready) {
		uv_mutex_lock(&g_state_mutex);
		running = g_running;
		sema = g_sema_index;
		pending = g_ring_count;
		uv_mutex_unlock(&g_state_mutex);
	}
	sqInt arr = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 6);
	if (!arr) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	interpreterProxy->storePointerofObjectwithValue(0, arr, interpreterProxy->integerObjectOf(UVP_PROTOCOL_VERSION));
	interpreterProxy->pushRemappableOop(arr);
	sqInt nm = makeByteString("LibUVPlugin");
	arr = interpreterProxy->popRemappableOop();
	if (!nm) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	interpreterProxy->storePointerofObjectwithValue(1, arr, nm);
	interpreterProxy->pushRemappableOop(arr);
	sqInt ver = makeByteString(uv_version_string());
	arr = interpreterProxy->popRemappableOop();
	if (!ver) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	interpreterProxy->storePointerofObjectwithValue(2, arr, ver);
	interpreterProxy->storePointerofObjectwithValue(3, arr, running ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
	interpreterProxy->storePointerofObjectwithValue(4, arr, interpreterProxy->integerObjectOf(sema));
	interpreterProxy->storePointerofObjectwithValue(5, arr, interpreterProxy->integerObjectOf((sqInt)pending));
	return interpreterProxy->methodReturnValue(arr);
}

/* 2. primitiveStart (1 arg: semaphoreIndex) -> true */
EXPORT(sqInt)
primitiveStart(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt semaOop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isIntegerObject(semaOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt semaIdx = interpreterProxy->integerValueOf(semaOop);
	if (semaIdx < 0 || semaIdx > 0xFFFF) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uv_mutex_lock(&g_state_mutex);
	if (g_running) {
		g_sema_index = (int)semaIdx;
		uv_mutex_unlock(&g_state_mutex);
		return interpreterProxy->methodReturnBool(1);
	}
	memset(g_handles, 0, sizeof(g_handles));
	if (uv_loop_init(&g_loop) != 0) {
		uv_mutex_unlock(&g_state_mutex);
		return interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
	}
	if (uv_async_init(&g_loop, &g_wake_async, onWakeAsync) != 0) {
		uv_loop_close(&g_loop);
		uv_mutex_unlock(&g_state_mutex);
		return interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
	}
	g_sema_index = (int)semaIdx;
	g_running = 1;
	if (uv_thread_create(&g_uv_thread, uvThreadMain, NULL) != 0) {
		g_running = 0;
		uv_close((uv_handle_t *)&g_wake_async, NULL);
		uv_run(&g_loop, UV_RUN_DEFAULT);
		uv_loop_close(&g_loop);
		uv_mutex_unlock(&g_state_mutex);
		return interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
	}
	uv_mutex_unlock(&g_state_mutex);
	return interpreterProxy->methodReturnBool(1);
}

/* 3. primitiveStop (0 args) -> true */
EXPORT(sqInt)
primitiveStop(void)
{
	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	stopLoopThread();
	return interpreterProxy->methodReturnBool(1);
}

/* 4. primitivePollEvents (1 arg: maxEvents) -> Array of #(handleId kind status aux payloadOrNil) */
EXPORT(sqInt)
primitivePollEvents(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt maxOop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isIntegerObject(maxOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt maxEv = interpreterProxy->integerValueOf(maxOop);
	if (maxEv < 1) maxEv = 1;
	if (maxEv > 256) maxEv = 256;

	UVPCompletion batch[256];
	uint32_t count = 0U;
	uv_mutex_lock(&g_state_mutex);
	while (count < (uint32_t)maxEv && g_ring_count > 0U) {
		batch[count++] = g_ring[g_ring_head];
		g_ring[g_ring_head].data = NULL;
		g_ring_head = (g_ring_head + 1U) % UVP_RING_CAP;
		g_ring_count--;
	}
	uv_mutex_unlock(&g_state_mutex);

	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), (sqInt)count);
	if (!arr) {
		for (uint32_t i = 0U; i < count; i++) free(batch[i].data);
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	for (uint32_t i = 0U; i < count; i++) {
		interpreterProxy->pushRemappableOop(arr);
		sqInt row = interpreterProxy->instantiateClassindexableSize(
			interpreterProxy->classArray(), 5);
		arr = interpreterProxy->popRemappableOop();
		if (!row) {
			for (uint32_t j = i; j < count; j++) free(batch[j].data);
			return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
		}
		interpreterProxy->storePointerofObjectwithValue(0, row, interpreterProxy->integerObjectOf((sqInt)batch[i].handle_id));
		interpreterProxy->storePointerofObjectwithValue(1, row, interpreterProxy->integerObjectOf((sqInt)batch[i].kind));
		interpreterProxy->storePointerofObjectwithValue(2, row, interpreterProxy->integerObjectOf((sqInt)batch[i].status));
		interpreterProxy->storePointerofObjectwithValue(3, row, interpreterProxy->integerObjectOf((sqInt)batch[i].aux));
		if (batch[i].data) {
			interpreterProxy->pushRemappableOop(arr);
			interpreterProxy->pushRemappableOop(row);
			sqInt pay = makeByteArray(batch[i].data, batch[i].data_len);
			row = interpreterProxy->popRemappableOop();
			arr = interpreterProxy->popRemappableOop();
			free(batch[i].data);
			if (!pay) {
				for (uint32_t j = i + 1U; j < count; j++) free(batch[j].data);
				return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
			}
			interpreterProxy->storePointerofObjectwithValue(4, row, pay);
		} else {
			interpreterProxy->storePointerofObjectwithValue(4, row, interpreterProxy->nilObject());
		}
		interpreterProxy->storePointerofObjectwithValue((sqInt)i, arr, row);
	}
	return interpreterProxy->methodReturnValue(arr);
}

/* 5. primitiveTimerStart (2 args: timeoutMs, repeatMs) -> handleId */
EXPORT(sqInt)
primitiveTimerStart(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt repOop = interpreterProxy->stackValue(0);
	sqInt toOop  = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(toOop) || !interpreterProxy->isIntegerObject(repOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt timeout = interpreterProxy->integerValueOf(toOop);
	sqInt repeat  = interpreterProxy->integerValueOf(repOop);
	if (timeout < 0 || repeat < 0) return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	cmd->type = UVP_CMD_TIMER_START;
	cmd->arg1 = (int64_t)timeout;
	cmd->arg2 = (int64_t)repeat;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 6. primitiveCloseHandle (1 arg: handleId) -> true */
EXPORT(sqInt)
primitiveCloseHandle(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt idOop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isIntegerObject(idOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	cmd->type = UVP_CMD_CLOSE_HANDLE;
	cmd->handle_id = (int64_t)interpreterProxy->integerValueOf(idOop);
	if (enqueueCommand(cmd, 0) < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnBool(1);
}

/* 7. primitiveSpawn (4 args: file, argsArray, cwdOrNil, envArrayOrNil) -> handleId */
EXPORT(sqInt)
primitiveSpawn(void)
{
	if (interpreterProxy->methodArgumentCount() != 4) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt envOop  = interpreterProxy->stackValue(0);
	sqInt cwdOop  = interpreterProxy->stackValue(1);
	sqInt argsOop = interpreterProxy->stackValue(2);
	sqInt fileOop = interpreterProxy->stackValue(3);

	char *fileStr = NULL;
	if (!extractCString(fileOop, &fileStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (!interpreterProxy->isArray(argsOop)) {
		free(fileStr);
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt nArgs = interpreterProxy->stSizeOf(argsOop);
	if (nArgs < 0 || (uint64_t)nArgs > UVP_MAX_ARGS) {
		free(fileStr);
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	char **argv = (char **)calloc((size_t)nArgs + 2U, sizeof(char *));
	if (!argv) {
		free(fileStr);
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	}
	argv[0] = dupStrN(fileStr, strlen(fileStr));
	if (!argv[0]) {
		free(argv);
		free(fileStr);
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	}
	for (sqInt i = 0; i < nArgs; i++) {
		sqInt item = interpreterProxy->fetchPointerofObject(i, argsOop);
		if (!extractCString(item, &argv[i + 1])) {
			freeStrArray(argv, (size_t)i + 1U);
			free(fileStr);
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
	}

	char *cwdStr = NULL;
	if (cwdOop != interpreterProxy->nilObject()) {
		if (!extractCString(cwdOop, &cwdStr)) {
			freeStrArray(argv, (size_t)nArgs + 1U);
			free(fileStr);
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
	}

	char **envp = NULL;
	size_t envLen = 0;
	if (envOop != interpreterProxy->nilObject()) {
		if (!interpreterProxy->isArray(envOop)) {
			free(cwdStr); freeStrArray(argv, (size_t)nArgs + 1U); free(fileStr);
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
		sqInt nEnv = interpreterProxy->stSizeOf(envOop);
		if (nEnv < 0 || (uint64_t)nEnv > UVP_MAX_ARGS) {
			free(cwdStr); freeStrArray(argv, (size_t)nArgs + 1U); free(fileStr);
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
		envp = (char **)calloc((size_t)nEnv + 1U, sizeof(char *));
		if (!envp) {
			free(cwdStr); freeStrArray(argv, (size_t)nArgs + 1U); free(fileStr);
			return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
		}
		for (sqInt i = 0; i < nEnv; i++) {
			sqInt item = interpreterProxy->fetchPointerofObject(i, envOop);
			if (!extractCString(item, &envp[i])) {
				freeStrArray(envp, (size_t)i); free(cwdStr);
				freeStrArray(argv, (size_t)nArgs + 1U); free(fileStr);
				return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
			}
		}
		envLen = (size_t)nEnv;
	}

	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) {
		freeStrArray(envp, envLen); free(cwdStr);
		freeStrArray(argv, (size_t)nArgs + 1U); free(fileStr);
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	}
	cmd->type = UVP_CMD_SPAWN;
	cmd->str1 = fileStr;
	cmd->str2 = cwdStr;
	cmd->str_array1 = argv;
	cmd->str_array1_len = (size_t)nArgs + 1U;
	cmd->str_array2 = envp;
	cmd->str_array2_len = envLen;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 8. primitiveProcessKill (2 args: handleId, signum) -> true */
EXPORT(sqInt)
primitiveProcessKill(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt sigOop = interpreterProxy->stackValue(0);
	sqInt idOop  = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(idOop) || !interpreterProxy->isIntegerObject(sigOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	cmd->type = UVP_CMD_PROCESS_KILL;
	cmd->handle_id = (int64_t)interpreterProxy->integerValueOf(idOop);
	cmd->arg1 = (int64_t)interpreterProxy->integerValueOf(sigOop);
	if (enqueueCommand(cmd, 0) < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnBool(1);
}

/* 9. primitiveFsEventStart (2 args: path, flags) -> handleId */
EXPORT(sqInt)
primitiveFsEventStart(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt flagsOop = interpreterProxy->stackValue(0);
	sqInt pathOop  = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(flagsOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	char *pathStr = NULL;
	if (!extractCString(pathOop, &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_FS_EVENT_START;
	cmd->str1 = pathStr;
	cmd->arg1 = (int64_t)interpreterProxy->integerValueOf(flagsOop);
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 10. primitiveFsStat (1 arg: path) -> handleId */
EXPORT(sqInt)
primitiveFsStat(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	char *pathStr = NULL;
	if (!extractCString(interpreterProxy->stackValue(0), &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_FS_STAT;
	cmd->str1 = pathStr;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 11. primitiveFsScandir (1 arg: path) -> handleId */
EXPORT(sqInt)
primitiveFsScandir(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	char *pathStr = NULL;
	if (!extractCString(interpreterProxy->stackValue(0), &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_FS_SCANDIR;
	cmd->str1 = pathStr;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 12. primitiveFsReadFile (2 args: path, maxBytes) -> handleId */
EXPORT(sqInt)
primitiveFsReadFile(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt maxOop  = interpreterProxy->stackValue(0);
	sqInt pathOop = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(maxOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt maxVal = interpreterProxy->integerValueOf(maxOop);
	if (maxVal < 0 || maxVal > 0x7FFFFFFF) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	char *pathStr = NULL;
	if (!extractCString(pathOop, &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_FS_READ_FILE;
	cmd->str1 = pathStr;
	cmd->arg1 = (int64_t)maxVal;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 13. primitiveFsWriteFile (2 args: path, bytes) -> handleId */
EXPORT(sqInt)
primitiveFsWriteFile(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt dataOop = interpreterProxy->stackValue(0);
	sqInt pathOop = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isBytes(dataOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	char *pathStr = NULL;
	if (!extractCString(pathOop, &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	size_t dlen = (size_t)interpreterProxy->byteSizeOf(dataOop);
	char *dcopy = dupStrN((const char *)interpreterProxy->firstIndexableField(dataOop), dlen);
	if (!dcopy) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); free(dcopy); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_FS_WRITE_FILE;
	cmd->str1 = pathStr;
	cmd->bytes = dcopy;
	cmd->bytes_len = dlen;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 14. primitiveGetAddrInfo (2 args: host, serviceOrNil) -> handleId */
EXPORT(sqInt)
primitiveGetAddrInfo(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt svcOop  = interpreterProxy->stackValue(0);
	sqInt hostOop = interpreterProxy->stackValue(1);
	char *hostStr = NULL, *svcStr = NULL;
	if (!extractCString(hostOop, &hostStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (svcOop != interpreterProxy->nilObject() && !extractCString(svcOop, &svcStr)) {
		free(hostStr);
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(hostStr); free(svcStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_GETADDRINFO;
	cmd->str1 = hostStr;
	cmd->str2 = svcStr;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 15. primitivePipeListen (2 args: pipePath, backlog) -> serverHandleId */
EXPORT(sqInt)
primitivePipeListen(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt backOop = interpreterProxy->stackValue(0);
	sqInt pathOop = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(backOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	char *pathStr = NULL;
	if (!extractCString(pathOop, &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_PIPE_LISTEN;
	cmd->str1 = pathStr;
	cmd->arg1 = (int64_t)interpreterProxy->integerValueOf(backOop);
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 16. primitivePipeConnect (1 arg: pipePath) -> clientHandleId */
EXPORT(sqInt)
primitivePipeConnect(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	char *pathStr = NULL;
	if (!extractCString(interpreterProxy->stackValue(0), &pathStr)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(pathStr); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_PIPE_CONNECT;
	cmd->str1 = pathStr;
	int64_t id = enqueueCommand(cmd, 1);
	if (id < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* 17. primitivePipeWrite (2 args: handleId, bytes) -> true */
EXPORT(sqInt)
primitivePipeWrite(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt dataOop = interpreterProxy->stackValue(0);
	sqInt idOop   = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(idOop) || !interpreterProxy->isBytes(dataOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	size_t dlen = (size_t)interpreterProxy->byteSizeOf(dataOop);
	char *dcopy = dupStrN((const char *)interpreterProxy->firstIndexableField(dataOop), dlen);
	if (!dcopy) return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	UVPCommand *cmd = (UVPCommand *)calloc(1, sizeof(UVPCommand));
	if (!cmd) { free(dcopy); return interpreterProxy->primitiveFailFor(PrimErrNoCMemory); }
	cmd->type = UVP_CMD_PIPE_WRITE;
	cmd->handle_id = (int64_t)interpreterProxy->integerValueOf(idOop);
	cmd->bytes = dcopy;
	cmd->bytes_len = dlen;
	if (enqueueCommand(cmd, 0) < 0) return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	return interpreterProxy->methodReturnBool(1);
}

EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveStartAccessorDepth = 0;
EXPORT(signed char) primitiveStopAccessorDepth = 0;
EXPORT(signed char) primitivePollEventsAccessorDepth = 0;
EXPORT(signed char) primitiveTimerStartAccessorDepth = 0;
EXPORT(signed char) primitiveCloseHandleAccessorDepth = 0;
EXPORT(signed char) primitiveSpawnAccessorDepth = 1;
EXPORT(signed char) primitiveProcessKillAccessorDepth = 0;
EXPORT(signed char) primitiveFsEventStartAccessorDepth = 0;
EXPORT(signed char) primitiveFsStatAccessorDepth = 0;
EXPORT(signed char) primitiveFsScandirAccessorDepth = 0;
EXPORT(signed char) primitiveFsReadFileAccessorDepth = 0;
EXPORT(signed char) primitiveFsWriteFileAccessorDepth = 0;
EXPORT(signed char) primitiveGetAddrInfoAccessorDepth = 0;
EXPORT(signed char) primitivePipeListenAccessorDepth = 0;
EXPORT(signed char) primitivePipeConnectAccessorDepth = 0;
EXPORT(signed char) primitivePipeWriteAccessorDepth = 0;
