#ifndef MICROS_COMMON_SCHEDULER_RETURN_WORK_H
#define MICROS_COMMON_SCHEDULER_RETURN_WORK_H

#if defined(MICROS_BUILD_SCHEDULER_TEST)

#include "micros/kernel_objects.h"

enum micros_obj02_return_mode {
    OBJ02_RETURN_START,
    OBJ02_RETURN_USER,
    OBJ02_RETURN_CAPTURED,
    OBJ02_RETURN_IDLE,
};

void micros_obj02_return_begin(
    enum micros_obj02_return_mode mode,
    struct micros_thread_handle outgoing
);
void micros_obj02_return_validation(void);
void micros_obj02_return_end(struct micros_thread_handle selected);
void micros_obj02_return_cancel(void);
bool obj02_return_report(void);

#define OBJ02_RETURN_BEGIN(mode, outgoing) \
    micros_obj02_return_begin((mode), (outgoing))
#define OBJ02_RETURN_END(selected) micros_obj02_return_end((selected))
#define OBJ02_RETURN_CANCEL() micros_obj02_return_cancel()
#define OBJ02_VALIDATE_CONTEXT(thread, context) \
    (micros_obj02_return_validation(), user_execution_validate_context((thread), (context)))

#else

#define OBJ02_RETURN_BEGIN(mode, outgoing) ((void)0)
#define OBJ02_RETURN_END(selected) ((void)0)
#define OBJ02_RETURN_CANCEL() ((void)0)
#define OBJ02_VALIDATE_CONTEXT(thread, context) \
    user_execution_validate_context((thread), (context))

#endif

#endif
