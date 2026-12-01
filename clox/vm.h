#ifndef clox_vm_h
#define clox_vm_h

#include "object.h"
#include "table.h"
#include "value.h"

#define FRAMES_MAX 64

typedef struct {
  Obj* callable;
  uint8_t* ip;
  Value* slots;
} CallFrame;

typedef struct {
  CallFrame frames[FRAMES_MAX];
  int frameCount;

  Value* stack;
  Value* stackTop;
  int stackCapacity;
  Table globalNames;
  Table immutableGlobals;
  ValueArray globalValues;
  Table strings;
  Obj* objects;
  ObjUpvalue* openUpvalues;

  size_t bytesAllocated;
  size_t nextGC;

  int grayCount;
  int grayCapacity;
  Obj** grayStack;

  bool hasPendingPush;
  Value pendingPush;
} VM;

typedef enum {
  INTERPRET_OK,
  INTERPRET_COMPILE_ERROR,
  INTERPRET_RUNTIME_ERROR
} InterpretResult;

extern VM vm;

void initVM();
void freeVM();
InterpretResult interpret(const char* source);
void push(Value value);
Value pop();

#endif
