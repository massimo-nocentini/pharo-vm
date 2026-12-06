/* NoMemProbePlugin.c: a test-only external plugin for the probe of
 * CoInterpreter>>ceActivateFailingPrimitiveMethod: (pharo-12-fixes-prim).
 * primitiveNoMemoryIf: answers 42 when its argument is false and fails with
 * PrimErrNoMemory when it is true, so that the VM retries it after a scavenge
 * and then after a full GC.  primitiveCalls answers how often it ran. */
#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"

#ifndef PrimErrNoMemory
# define PrimErrNoMemory 9
#endif

static struct VirtualMachine *interpreterProxy;
static sqInt calls;

EXPORT(const char*) getModuleName(void) { return "NoMemProbePlugin"; }
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter) { interpreterProxy = anInterpreter; return 1; }
EXPORT(sqInt) initialiseModule(void) { return 1; }

EXPORT(sqInt) primitiveNoMemoryIf(void)
{
	calls++;
	if (interpreterProxy->stackValue(0) == interpreterProxy->trueObject())
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	return interpreterProxy->methodReturnInteger(42);
}

EXPORT(sqInt) primitiveCalls(void)
{
	return interpreterProxy->methodReturnInteger(calls);
}
