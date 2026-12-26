/* Local build config for vendored libffi (Linux/x86_64):
 * equivalent of the autotools-generated fficonfig.h.
 * See README.md. */
#define FFI_CLOSURES 1
#define HAVE_AS_X86_64_UNWIND_SECTION_TYPE 1
#define HAVE_AS_CFI_PSEUDO_OP 1
#define HAVE_RO_EH_FRAME 1
#define EH_FRAME_FLAGS "a"
#define SIZEOF_LONG_DOUBLE 16
#define HAVE_LONG_DOUBLE 1
#ifdef __ASSEMBLER__
#define FFI_HIDDEN(name) .hidden name
#else
#define FFI_HIDDEN __attribute__((visibility("hidden")))
#endif
#define HAVE_ALLOCA_H 1
#define HAVE_MEMCPY 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define STDC_HEADERS 1
#define HAVE_AS_X86_PCREL 1
