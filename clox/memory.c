#include <stdlib.h>

#include "compiler.h"
#include "memory.h"
#include "vm.h"

#ifdef DEBUG_LOG_GC
#include <stdio.h>
#endif

#define GC_HEAP_GROW_FACTOR 2

void* reallocate(void* pointer, size_t oldSize, size_t newSize) {
  vm.bytesAllocated += newSize - oldSize;

  if (newSize > oldSize) {
#ifdef DEBUG_STRESS_GC
    collectGarbage();
#endif

    if (vm.bytesAllocated > vm.nextGC) {
      collectGarbage();
    }
  }

  if (newSize == 0) {
    free(pointer);
    return NULL;
  }

  void* result = realloc(pointer, newSize);
  if (result == NULL) exit(1);
  return result;
}

void markObject(Obj* object) {
  if (object == NULL || object->isMarked) return;

#ifdef DEBUG_LOG_GC
  printf("%p mark ", (void*)object);
  printValue(OBJ_VAL(object));
  printf("\n");
#endif

  object->isMarked = true;

  if (vm.grayCapacity < vm.grayCount + 1) {
    vm.grayCapacity = GROW_CAPACITY(vm.grayCapacity);
    vm.grayStack = (Obj**)realloc(
        vm.grayStack, sizeof(Obj*) * vm.grayCapacity);
    if (vm.grayStack == NULL) exit(1);
  }

  vm.grayStack[vm.grayCount++] = object;
}

void markValue(Value value) {
  if (IS_OBJ(value)) markObject(AS_OBJ(value));
}

void countObjectReference(Obj* object) {
  if (object != NULL) object->referenceCount++;
}

static void countValueReference(Value value) {
  if (IS_OBJ(value)) countObjectReference(AS_OBJ(value));
}

static void markArray(ValueArray* array) {
  for (int i = 0; i < array->count; i++) {
    markValue(array->values[i]);
  }
}

static void blackenObject(Obj* object) {
#ifdef DEBUG_LOG_GC
  printf("%p blacken ", (void*)object);
  printValue(OBJ_VAL(object));
  printf("\n");
#endif

  switch (object->type) {
    case OBJ_CLOSURE: {
      ObjClosure* closure = (ObjClosure*)object;
      markObject((Obj*)closure->function);
      for (int i = 0; i < closure->upvalueCount; i++) {
        markObject((Obj*)closure->upvalues[i]);
      }
      break;
    }
    case OBJ_FUNCTION: {
      ObjFunction* function = (ObjFunction*)object;
      markObject((Obj*)function->name);
      markArray(&function->chunk.constants);
      break;
    }
    case OBJ_UPVALUE:
      markValue(((ObjUpvalue*)object)->closed);
      break;
    case OBJ_NATIVE:
    case OBJ_STRING:
      break;
  }
}

static void freeObject(Obj* object) {
#ifdef DEBUG_LOG_GC
  printf("%p free type %d\n", (void*)object, object->type);
#endif

  switch (object->type) {
    case OBJ_CLOSURE: {
      ObjClosure* closure = (ObjClosure*)object;
      FREE_ARRAY(ObjUpvalue*, closure->upvalues,
                 closure->upvalueCount);
      FREE(ObjClosure, object);
      break;
    }
    case OBJ_FUNCTION: {
      ObjFunction* function = (ObjFunction*)object;
      freeChunk(&function->chunk);
      FREE(ObjFunction, object);
      break;
    }
    case OBJ_NATIVE:
      FREE(ObjNative, object);
      break;
    case OBJ_STRING: {
      ObjString* string = (ObjString*)object;
      FREE_ARRAY(char, string->chars, string->length + 1);
      FREE(ObjString, object);
      break;
    }
    case OBJ_UPVALUE:
      FREE(ObjUpvalue, object);
      break;
  }
}

static void countArrayReferences(ValueArray* array) {
  for (int i = 0; i < array->count; i++) {
    countValueReference(array->values[i]);
  }
}

static void countTableReferences(Table* table) {
  for (int i = 0; i < table->capacity; i++) {
    Entry* entry = &table->entries[i];
    if (!entry->occupied) continue;
    countValueReference(entry->key);
    countValueReference(entry->value);
  }
}

static void countObjectReferences(Obj* object) {
  switch (object->type) {
    case OBJ_CLOSURE: {
      ObjClosure* closure = (ObjClosure*)object;
      countObjectReference((Obj*)closure->function);
      for (int i = 0; i < closure->upvalueCount; i++) {
        countObjectReference((Obj*)closure->upvalues[i]);
      }
      break;
    }
    case OBJ_FUNCTION: {
      ObjFunction* function = (ObjFunction*)object;
      countObjectReference((Obj*)function->name);
      countArrayReferences(&function->chunk.constants);
      break;
    }
    case OBJ_UPVALUE:
      countValueReference(((ObjUpvalue*)object)->closed);
      break;
    case OBJ_NATIVE:
    case OBJ_STRING:
      break;
  }
}

static void countRootReferences() {
  if (vm.stack != NULL) {
    for (Value* slot = vm.stack; slot < vm.stackTop; slot++) {
      countValueReference(*slot);
    }
  }

  for (int i = 0; i < vm.frameCount; i++) {
    countObjectReference(vm.frames[i].callable);
  }

  for (ObjUpvalue* upvalue = vm.openUpvalues;
       upvalue != NULL; upvalue = upvalue->next) {
    countObjectReference((Obj*)upvalue);
  }

  countTableReferences(&vm.globalNames);
  countTableReferences(&vm.immutableGlobals);
  countArrayReferences(&vm.globalValues);

  if (vm.hasPendingPush) {
    countValueReference(vm.pendingPush);
  }

  countCompilerRoots();
}

static void releaseObjectReferences(Obj* object) {
  switch (object->type) {
    case OBJ_CLOSURE: {
      ObjClosure* closure = (ObjClosure*)object;
      closure->function->obj.referenceCount--;
      for (int i = 0; i < closure->upvalueCount; i++) {
        if (closure->upvalues[i] != NULL) {
          closure->upvalues[i]->obj.referenceCount--;
        }
      }
      break;
    }
    case OBJ_FUNCTION: {
      ObjFunction* function = (ObjFunction*)object;
      if (function->name != NULL) function->name->obj.referenceCount--;
      for (int i = 0; i < function->chunk.constants.count; i++) {
        Value value = function->chunk.constants.values[i];
        if (IS_OBJ(value)) AS_OBJ(value)->referenceCount--;
      }
      break;
    }
    case OBJ_UPVALUE: {
      Value value = ((ObjUpvalue*)object)->closed;
      if (IS_OBJ(value)) AS_OBJ(value)->referenceCount--;
      break;
    }
    case OBJ_NATIVE:
    case OBJ_STRING:
      break;
  }
}

static void collectUnreferenced() {
  for (Obj* object = vm.objects; object != NULL; object = object->next) {
    object->referenceCount = 0;
  }

  countRootReferences();
  for (Obj* object = vm.objects; object != NULL; object = object->next) {
    countObjectReferences(object);
  }

  bool removed;
  do {
    removed = false;
    Obj* previous = NULL;
    Obj* object = vm.objects;

    while (object != NULL) {
      if (object->referenceCount == 0) {
        Obj* unreferenced = object;
        object = object->next;

        if (previous != NULL) {
          previous->next = object;
        } else {
          vm.objects = object;
        }

        if (unreferenced->type == OBJ_STRING) {
          tableDelete(&vm.strings, OBJ_VAL(unreferenced));
        }
        releaseObjectReferences(unreferenced);
        freeObject(unreferenced);
        removed = true;
      } else {
        previous = object;
        object = object->next;
      }
    }
  } while (removed);
}

static void markRoots() {
  if (vm.stack != NULL) {
    for (Value* slot = vm.stack; slot < vm.stackTop; slot++) {
      markValue(*slot);
    }
  }

  for (int i = 0; i < vm.frameCount; i++) {
    markObject(vm.frames[i].callable);
  }

  for (ObjUpvalue* upvalue = vm.openUpvalues;
       upvalue != NULL; upvalue = upvalue->next) {
    markObject((Obj*)upvalue);
  }

  markTable(&vm.globalNames);
  markTable(&vm.immutableGlobals);
  markArray(&vm.globalValues);

  if (vm.hasPendingPush) {
    markValue(vm.pendingPush);
  }

  markCompilerRoots();
}

static void traceReferences() {
  while (vm.grayCount > 0) {
    Obj* object = vm.grayStack[--vm.grayCount];
    blackenObject(object);
  }
}

static void sweep() {
  Obj* previous = NULL;
  Obj* object = vm.objects;
  while (object != NULL) {
    if (object->isMarked) {
      object->isMarked = false;
      previous = object;
      object = object->next;
    } else {
      Obj* unreached = object;
      object = object->next;
      if (previous != NULL) {
        previous->next = object;
      } else {
        vm.objects = object;
      }
      freeObject(unreached);
    }
  }
}

void collectGarbage() {
#ifdef DEBUG_LOG_GC
  printf("-- gc begin\n");
  size_t before = vm.bytesAllocated;
#endif

  collectUnreferenced();
  markRoots();
  traceReferences();
  tableRemoveWhite(&vm.strings);
  sweep();

  vm.nextGC = vm.bytesAllocated * GC_HEAP_GROW_FACTOR;

#ifdef DEBUG_LOG_GC
  printf("-- gc end\n");
  printf("   collected %zu bytes (from %zu to %zu) next at %zu\n",
         before - vm.bytesAllocated, before, vm.bytesAllocated,
         vm.nextGC);
#endif
}

void freeObjects() {
  Obj* object = vm.objects;
  while (object != NULL) {
    Obj* next = object->next;
    freeObject(object);
    object = next;
  }

  free(vm.grayStack);
  vm.grayStack = NULL;
  vm.grayCapacity = 0;
  vm.grayCount = 0;
}
