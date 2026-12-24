#ifndef WINUC_WOW64_EXCEPTION_H
#define WINUC_WOW64_EXCEPTION_H
/* Bind native exception delivery after AMD64 ntdll is available. */
void wow64_exception_init(void);
#endif
