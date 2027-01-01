/* Stub for compiler-rt's __cpu_model, which the PS5 payload SDK does not ship.
 * UnRAR uses __builtin_cpu_supports() to pick SSE/AES code paths. With all
 * feature bits zero, UnRAR uses its portable scalar implementations, which
 * produce identical output. Only used for the PS5 build. */
struct __processor_model {
    unsigned int __cpu_vendor;
    unsigned int __cpu_type;
    unsigned int __cpu_subtype;
    unsigned int __cpu_features[1];
};
struct __processor_model __cpu_model = {0, 0, 0, {0}};
