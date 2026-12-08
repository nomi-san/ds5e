/* Compiles protocol.h as C and reports the struct sizes the C compiler sees. MIT License. */
#include <ds5e/protocol.h>

size_t ds5e_c_sizeof_state(void) { return sizeof(ds5e_state); }
size_t ds5e_c_sizeof_status(void) { return sizeof(ds5e_status); }
size_t ds5e_c_sizeof_feedback(void) { return sizeof(ds5e_feedback); }
size_t ds5e_c_sizeof_challenge(void) { return sizeof(ds5e_challenge); }
