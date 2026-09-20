/* EventToken.h —— Windows SDK 里的一行头文件，MinGW-w64 没带。
 * WebView2.h 里 #include "EventToken.h" 就是为了拿下面这个结构（WinRT 事件令牌）。
 * 放在 third_party/ 里补上，不改 SDK 头文件的任何一行。 */
#ifndef _EVENTTOKEN_H_
#define _EVENTTOKEN_H_

#ifndef __eventtoken_h__
#define __eventtoken_h__

typedef struct EventRegistrationToken
{
    __int64 value;
} EventRegistrationToken;

#endif /* __eventtoken_h__ */
#endif /* _EVENTTOKEN_H_ */
