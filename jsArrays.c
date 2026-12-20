#include "jsArrays.h"
#include <ffi.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>

typedef union {
	int64_t bits64;
	int32_t bits32[2];
	int16_t bits16[4];
	int8_t bits8[8];
} Element;

typedef enum {
	FAILURE,
	SUCCESS,
} Result;

static bool validSize(size_t size);
static Result setupMethod(JsArray self, int i);
static void resize(JsArray self);
static void resizeTo(JsArray self, size_t size);

static void xerrorOut(const char *message);

#define UNUSED __attribute__((unused))
static void sortHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void reduceHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void mapHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void concatHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void appendHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void printHandler(ffi_cif* cif UNUSED, void* ret UNUSED, void** args, void* user_data);
static void lengthHandler(ffi_cif* cif UNUSED, void* ret, void** args UNUSED, void* user_data);
static void cloneHandler(ffi_cif* cif UNUSED, void* ret, void** args UNUSED, void* user_data);
static void someHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void everyHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void getHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void setHandler(ffi_cif* cif UNUSED, void* ret UNUSED, void** args, void* user_data);

static JsArray sortingFunc(JsArray self, Comp comp);
static int64_t reducingFunc(JsArray self, Reduce reduce, int64_t start);
static JsArray mappingFunc(JsArray self, Map map);
static JsArray concattingFunc(JsArray self, JsArray other);

static size_t appendingFunc(JsArray self, int64_t item);

static void printingFunc(JsArray self, char *preamble, char *separator, char *end);
static void printElement(JsArray self, int64_t item);

static JsArray cloningFunc(JsArray self);

static bool someFunc(JsArray self, Test test);
static bool everyFunc(JsArray self, Test test);

static int64_t gettingFunc(JsArray self, size_t index);
static void settingFunc(JsArray self, size_t index, int64_t item);

static bool normalizeIndex(JsArray self, int64_t *index);

static void shuffleHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data);
static void shufflingFunc(JsArray self);

struct jsArrayData {
	Element *arr;
	size_t elementSize;
	size_t len, cap;
	ffi_closure **closures;
	ffi_cif *cifs;
};

enum { M_SORT, M_REDUCE, M_MAP, M_CONCAT, M_APPEND, M_PRINT, M_LENGTH, M_CLONE, M_SOME, M_EVERY, M_GET, M_SET, M_SHUFFLE, NUM_METHODS };

typedef void (*HandlerFunc)(ffi_cif* cif, void* ret, void** args, void* user_data);

typedef struct {
	unsigned int nargs;
	ffi_type *rtype;
	ffi_type **atypes;
	HandlerFunc handler;
	size_t offset;
} FuncData;

static ffi_type *sortArgTypes[]		= 	{ &ffi_type_pointer };
static ffi_type *reduceArgTypes[]	= 	{ &ffi_type_pointer, &ffi_type_sint64 };
static ffi_type *mapArgTypes[]		= 	{ &ffi_type_pointer };
static ffi_type *concatArgTypes[]	= 	{ &ffi_type_pointer };
static ffi_type *appendArgTypes[]	= 	{ &ffi_type_sint64 };
static ffi_type *printArgTypes[]	= 	{ &ffi_type_pointer, &ffi_type_pointer, &ffi_type_pointer };
#define lengthArgTypes				NULL
#define cloneArgTypes				NULL
static ffi_type *someArgTypes[]		= 	{ &ffi_type_pointer };
static ffi_type *everyArgTypes[]	= 	{ &ffi_type_pointer };
static ffi_type *getArgTypes[]		= 	{ &ffi_type_sint64 };
static ffi_type *setArgTypes[]		= 	{ &ffi_type_sint64, &ffi_type_sint64 };
#define shuffleArgTypes				NULL

#define FUNCDATA(method_name, n, r) { \
	.nargs = (n), \
	.rtype = (r), \
	.atypes = method_name##ArgTypes, \
	.handler = method_name##Handler, \
	.offset = offsetof(struct jsArrayWrapper, method_name) \
}

static FuncData funcData[NUM_METHODS] = {
	[M_SORT]	= FUNCDATA(sort, 1, &ffi_type_pointer),
	[M_REDUCE]	= FUNCDATA(reduce, 2, &ffi_type_sint64),
	[M_MAP]		= FUNCDATA(map, 1, &ffi_type_pointer),
	[M_CONCAT]	= FUNCDATA(concat, 1, &ffi_type_pointer),
	[M_APPEND]	= FUNCDATA(append, 1, &ffi_type_uint64),
	[M_PRINT]	= FUNCDATA(print, 3, &ffi_type_void),
	[M_LENGTH]	= FUNCDATA(length, 0, &ffi_type_sint),
	[M_CLONE]	= FUNCDATA(clone, 0, &ffi_type_pointer),
	[M_SOME]	= FUNCDATA(some, 1, &ffi_type_uint8),
	[M_EVERY]	= FUNCDATA(every, 1, &ffi_type_uint8),
	[M_GET]		= FUNCDATA(get, 1, &ffi_type_sint64),
	[M_SET]		= FUNCDATA(set, 2, &ffi_type_void),
	[M_SHUFFLE]	= FUNCDATA(shuffle, 0, &ffi_type_pointer),
};

#undef FUNCDATA

JsArray JsArrayNew(size_t size) {
	if (!validSize(size)) return NULL;

	JsArray self = calloc(1, sizeof(struct jsArrayWrapper));
	if (!self) goto fail;

	self->data = calloc(1, sizeof(struct jsArrayData));
	if (!self->data) goto fail;

	self->data->arr = calloc(1, sizeof(Element));
	if (!self->data->arr) goto fail;
	self->data->len = 0;
	self->data->cap = 8 / size;
	self->data->elementSize = size;

	self->data->closures = (ffi_closure **) calloc(NUM_METHODS, sizeof(ffi_closure *));
	self->data->cifs = calloc(NUM_METHODS, sizeof(ffi_cif));
	if (!self->data->closures || !self->data->cifs) goto fail;

	for (int i = 0; i < NUM_METHODS; i++)
		if (setupMethod(self, i) == FAILURE)
			goto fail;

	return self;
fail:
	if (self) JsArrayFree(self);
	return NULL;
}

static bool validSize(size_t size) {
	return (bool) (size == sizeof(int64_t) || size == sizeof(int32_t) || size == sizeof(int16_t) || size == sizeof(int8_t));
}

static Result setupMethod(JsArray self, int i) {
	void *code = NULL;
	self->data->closures[i] = ffi_closure_alloc(sizeof(ffi_closure), &code);
	if (!self->data->closures[i])
		return FAILURE;

	FuncData data = funcData[i];

	if (
		ffi_prep_cif(&self->data->cifs[i], FFI_DEFAULT_ABI, data.nargs, data.rtype, data.atypes) != FFI_OK
		|| ffi_prep_closure_loc(self->data->closures[i], &self->data->cifs[i], data.handler, self, code) != FFI_OK
	)
		return FAILURE;

	*(void **)((uint8_t *)self + data.offset) = code;

	return SUCCESS;
}

static void resizeTo(JsArray self, size_t size) {
	if (self->data->cap >= size) return;

	while (self->data->cap < size) {
		self->data->cap *= 2;
	}

	resize(self);
}

static void resize(JsArray self) {
	void *newBuffer = realloc(self->data->arr, self->data->cap * self->data->elementSize);

	if (newBuffer == NULL) {
		fprintf(stderr, "Bad realloc");
		abort();
	}

	self->data->arr = newBuffer;
}

void JsArrayFree(JsArray self) {
	if (!self) return;

	if (!self->data) goto free_end;
	if (self->data->arr) free(self->data->arr);
	if (self->data->closures)
		for (int i = 0; i < NUM_METHODS; i++)
			if(self->data->closures[i])
				ffi_closure_free(self->data->closures[i]);

	if (self->data->closures) free((void *) self->data->closures);
	if (self->data->cifs) free(self->data->cifs);
	free(self->data);

free_end:
	free(self);
}

static void xerrorOut(const char *message) {
	fprintf(stderr, "%s\n", message);
	abort();
}

static void sortHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	Comp cmp = *(Comp*)args[0];

	*(JsArray*) ret = sortingFunc(self, cmp);
}

static JsArray sortingFunc(JsArray self, Comp comp) {
	for (size_t i = 0; i + 1 < self->data->len; i++) {
		size_t min = i;

		for (size_t j = i + 1; j < self->data->len; j++)
			if (comp(gettingFunc(self, j), gettingFunc(self, min))) min = j;

		if (min != i) {
			int64_t temp = gettingFunc(self, min);
			settingFunc(self, min, gettingFunc(self, i));
			settingFunc(self, i, temp);
		}
	}

	return self;
}

static void reduceHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	Reduce reduce = *(Reduce*) args[0];
	int64_t start = *(int64_t *) args[1];

	*(int64_t *) ret = reducingFunc(self, reduce, start);
}

static int64_t reducingFunc(JsArray self, Reduce reduce, int64_t start) {
	int64_t accumulator = start;

	for (unsigned int i = 0; i < self->data->len; i++)
		accumulator = reduce(accumulator, gettingFunc(self, i));

	return accumulator;
}

static void mapHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	Map map = *(Map *) args[0];

	*(JsArray*) ret = mappingFunc(self, map);
}

static JsArray mappingFunc(JsArray self, Map map) {
	for (size_t i = 0; i < self->data->len; i++) {
		settingFunc(self, i, map(gettingFunc(self, i)));
	}

	return self;
}

static void concatHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	JsArray other = *(JsArray *) args[0];

	*(JsArray*) ret = concattingFunc(self, other);
}

static JsArray concattingFunc(JsArray self, JsArray other) {
	resizeTo(self, self->data->len + other->data->len);

	size_t len = other->data->len;

	for (size_t i = 0; i < len; i++)
		appendingFunc(self, gettingFunc(other, i));

	return self;
}

static void appendHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	int64_t item = *(int64_t *) args[0];

	*(size_t *) ret = appendingFunc(self, item);
}

static size_t appendingFunc(JsArray self, int64_t item) {
	if (self->data->len >= self->data->cap) {
		resizeTo(self, self->data->cap * 2);
	}

	settingFunc(self, self->data->len++, item);

	return self->data->len;
}

static void printHandler(ffi_cif* cif UNUSED, void* ret UNUSED, void** args, void* user_data) {
	JsArray self = user_data;
	char *preamble = *(char **) args[0];
	char *separator = *(char **) args[1];
	char *end = *(char **) args[2];

	printingFunc(self, preamble, separator, end);
}

static void printingFunc(JsArray self, char *preamble, char *separator, char *end) {
	printf("%s", preamble);

	for (size_t i = 0; i < self->data->len; i++) {
		if (i != 0) printf("%s", separator);
		printElement(self, gettingFunc(self, i));
	}

	printf("%s", end);
}

static void printElement(JsArray self, int64_t item) {
	switch (self->data->elementSize) {
		case sizeof(int64_t): printf("%" PRId64, item); break;
		case sizeof(int32_t): printf("%" PRId32, (int32_t) item); break;
		case sizeof(int16_t): printf("%" PRId16, (int16_t) item); break;
		case sizeof(int8_t): printf("%" PRId8, (int8_t) item); break;
		default: xerrorOut("Failed print");
	}
}

static void lengthHandler(ffi_cif* cif UNUSED, void* ret, void** args UNUSED, void* user_data) {
	JsArray self = user_data;

	*(ffi_arg*) ret = self->data->len;
}

static void cloneHandler(ffi_cif* cif UNUSED, void* ret, void** args UNUSED, void* user_data) {
	JsArray self = user_data;

	*(JsArray*) ret = cloningFunc(self);
}

static JsArray cloningFunc(JsArray self) {
	JsArray copy = JsArrayNew(self->data->elementSize);
	if (copy == NULL) return NULL;

	return concattingFunc(copy, self); // NOLINT(readability-suspicious-call-argument)
}

static void someHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	Test test = *(Test *) args[0];

	*(ffi_arg *) ret = (ffi_arg) someFunc(self, test);
}

static bool someFunc(JsArray self, Test test) {
	for (size_t i = 0; i < self->data->len; i++) {
		if (test(gettingFunc(self, i))) return true;
	}

	return false;
}

static void everyHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	Test test = *(Test *) args[0];

	*(ffi_arg*) ret = (ffi_arg) everyFunc(self, test);
}

static bool everyFunc(JsArray self, Test test) {
	for (size_t i = 0; i < self->data->len; i++) {
		if (!test(gettingFunc(self, i))) return false;
	}

	return true;
}

static void getHandler(ffi_cif* cif UNUSED, void* ret, void** args, void* user_data) {
	JsArray self = user_data;
	int64_t index = *(int64_t *) args[0];

	if (!normalizeIndex(self, &index))
		*(int64_t *) ret = 0;
	else
		*(int64_t *) ret = gettingFunc(self, (size_t) index);
}

static int64_t gettingFunc(JsArray self, size_t index) {
	switch (self->data->elementSize) {
		case sizeof(int64_t): return self->data->arr[index].bits64; break;
		case sizeof(int32_t): return self->data->arr[index / 2].bits32[index % 2]; break;
		case sizeof(int16_t): return self->data->arr[index / 4].bits16[index % 4]; break;
		case sizeof(int8_t): return self->data->arr[index / 8].bits8[index % 8]; break;
		default: xerrorOut("Failed get");
	}

	return 0;
}

static void setHandler(ffi_cif* cif UNUSED, void* ret UNUSED, void** args, void* user_data) {
	JsArray self = user_data;
	int64_t index = *(int64_t *) args[0];
	int64_t item = *(int64_t *) args[1];

	if (normalizeIndex(self, &index))
		settingFunc(self, (size_t) index, item);
}

static void settingFunc(JsArray self, size_t index, int64_t item) {
	switch (self->data->elementSize) {
		case sizeof(int64_t): self->data->arr[index].bits64 = item; break;
		case sizeof(int32_t): self->data->arr[index / 2].bits32[index % 2] = (int32_t) item; break;
		case sizeof(int16_t): self->data->arr[index / 4].bits16[index % 4] = (int16_t) item; break;
		case sizeof(int8_t): self->data->arr[index / 8].bits8[index % 8] = (int8_t) item; break;
		default: xerrorOut("Failed set");
	}
}

static bool normalizeIndex(JsArray self, int64_t *index) {
	int64_t i = *index;
	size_t len = self->data->len;

	if (i < 0) i += (int64_t) len;
	if (i < 0 || (size_t) i >= len) return false;

	*index = i;
	return true;
}

static void shuffleHandler(ffi_cif* cif UNUSED, void* ret, void** args UNUSED, void* user_data) {
	JsArray self = user_data;

	if (self->data->len >= 2)
		shufflingFunc(self);

	*(JsArray *) ret = self;
}

static void shufflingFunc(JsArray self) {
	size_t len = self->data->len;

	for (size_t i = len - 1; i > 0; i--) {
		size_t index = (size_t) rand() % (i + 1);

		int64_t curr = gettingFunc(self, i);
		int64_t other = gettingFunc(self, index);

		settingFunc(self, i, other);
		settingFunc(self, index, curr);
	}
}
