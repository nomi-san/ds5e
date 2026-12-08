/* Compiles protocol.h and setup.h as C and reports the struct sizes the C compiler sees. MIT License. */
#include <ds5e/protocol.h>
#include <ds5e/setup.h>

size_t ds5e_c_sizeof_header(void) { return sizeof(ds5e_header); }
size_t ds5e_c_sizeof_state(void) { return sizeof(ds5e_state); }
size_t ds5e_c_sizeof_status(void) { return sizeof(ds5e_status); }
size_t ds5e_c_sizeof_feedback(void) { return sizeof(ds5e_feedback); }
size_t ds5e_c_sizeof_challenge(void) { return sizeof(ds5e_challenge); }
size_t ds5e_c_sizeof_open(void) { return sizeof(ds5e_open); }
size_t ds5e_c_sizeof_setup_info(void) { return sizeof(ds5e_setup_info); }
size_t ds5e_c_sizeof_setup_config(void) { return sizeof(ds5e_setup_config); }
size_t ds5e_c_sizeof_setup_command(void) { return sizeof(ds5e_setup_command); }
