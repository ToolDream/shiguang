#ifndef SHIGUANG_SHARING_H
#define SHIGUANG_SHARING_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// Returned UTF-8 strings belong to the bridge and require SGFree.
char *SGPanel(const char *private_root);
char *SGMobilePanel(const char *private_root);
int SGNative(const char *private_root);
int SGMobileNative(const char *private_root);
char *SGState(void);
char *SGControl(const char *request_json);
char *SGMobileChoose(const char *frozen, const char *selection); // "" lists choices; JSON array narrows
char *SGMobileCapture(void); // JSON ceiling or a user-visible error
// Consumes an owned descriptor for an open regular file from byte zero (including on error).
char *SGMobileSubmitFD(const char *snapshot,const char *name,int fd);
char *SGMobileMirror(const char *app_group_file);
void SGFree(void *);
int SGActive(void);
int SGNeedsBaseline(void);
int SGActivateAfterBaseline(void);
void SGClipboardWarning(void);
void SGFile(const char *local_utf8_path);
void SGPNG(const void *data, size_t size);
char *SGExport(const char *item_id);
void *SGInboxPreview(const char *item_id, size_t *size);
void SGSuspend(void);
void SGResume(void);
void SGClose(void);
#ifdef __cplusplus
}
#endif
#endif
