/* Copyright (C) 2001-2025 Val Argunov (byte AT qsp DOT org) */
/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "hostfuncs.h"
#include "callbacks.h"
#include "common.h"
#include "errors.h"
#include "locations.h"
#include "mathops.h"
#include "names.h"
#include "statements.h"
#include "text.h"
#include "tuples.h"
#include "variant.h"

/* The namespace of the standard functions & profiles */
#define QSP_HOSTSTDNAMESPACE QSP_FMT("QSP")
QSP_DEFINE_SPECIAL_CHAR(QSP_HOSTNAMESDELIM, QSP_FMT('.'))

typedef struct
{
    QSP_CHAR *Name;
    QSP_CHAR *Profile;
    QSP_BOOL IsStatement;
    int MinArgsCount;
    int MaxArgsCount;
    int ResType;
    int Version[QSP_HOSTVERSIONPARTS]; /* the version of the profile that introduced the function */
} QSPStdHostFunc;

typedef struct
{
    QSP_CHAR *Name;
    int Version[QSP_HOSTVERSIONPARTS]; /* the latest version known to the engine */
} QSPStdHostProfile;

/* The standard functions & profiles, the only names allowed in the namespace "qsp." */
static QSPStdHostFunc qspStdHostFuncs[] =
{
    { QSP_FMT("QSP.DB.GET"), QSP_FMT("QSP.DB"), QSP_FALSE, 1, 1, QSP_TYPE_UNDEF, { 1, 0, 0 } },
    { QSP_FMT("QSP.DB.SET"), QSP_FMT("QSP.DB"), QSP_TRUE, 2, 2, QSP_TYPE_UNDEF, { 1, 0, 0 } },
    { QSP_FMT("QSP.DB.DEL"), QSP_FMT("QSP.DB"), QSP_TRUE, 1, 1, QSP_TYPE_UNDEF, { 1, 0, 0 } }
};

static QSPStdHostProfile qspStdHostProfiles[] =
{
    { QSP_FMT("QSP.DB"), { 1, 0, 0 } }
};

QSPHostFunc *qspHostFuncs = 0;
int qspHostFuncsCount = 0;
QSP_BOOL qspIsHostRegistryLocked = QSP_TRUE; /* opens with the runtime */
QSP_BOOL qspIsInHostCall = QSP_FALSE;

static int *qspHostFuncsOrder = 0; /* indices of the functions sorted by name */
static QSPHostProfile *qspHostProfiles = 0;
static int qspHostProfilesCount = 0;

INLINE QSP_BOOL qspCheckHostName(QSPString name, QSP_BOOL isDotRequired);
INLINE QSP_BOOL qspIsInStdNamespace(QSPString name);
INLINE QSPStdHostFunc *qspGetStdHostFunc(QSPString name);
INLINE QSPStdHostProfile *qspGetStdHostProfile(QSPString name);
INLINE int qspHostNameCompare(QSPString name, QSPString upperName);
INLINE QSPHostProfile *qspGetHostProfile(QSPString name);
INLINE QSP_BOOL qspParseHostVersion(QSPString version, int *parts);
INLINE int qspCompareHostVersions(int *first, int *second);
INLINE int qspHostFuncsOrderCompare(const void *index1, const void *index2);
INLINE int qspHostFuncNameCompare(const void *name, const void *index);
INLINE QSP_BOOL qspGetUpperName(QSPString name, QSPString *res);
INLINE void qspNormalizeHostValues(QSPVariant *values, int count);

void qspInitHostFuncs(void)
{
    qspHostFuncs = 0;
    qspHostFuncsCount = 0;
    qspHostFuncsOrder = 0;
    qspHostProfiles = 0;
    qspHostProfilesCount = 0;
    qspIsHostRegistryLocked = QSP_FALSE;
    qspIsInHostCall = QSP_FALSE;
}

void qspTerminateHostFuncs(void)
{
    int i;
    qspReleaseHostFunctions();
    for (i = 0; i < qspHostFuncsCount; ++i)
    {
        qspFreeString(&qspHostFuncs[i].Name);
        qspFreeString(&qspHostFuncs[i].OrigName);
    }
    for (i = 0; i < qspHostProfilesCount; ++i)
    {
        qspFreeString(&qspHostProfiles[i].Name);
        qspFreeString(&qspHostProfiles[i].Version);
    }
    if (qspHostFuncs) free(qspHostFuncs);
    if (qspHostFuncsOrder) free(qspHostFuncsOrder);
    if (qspHostProfiles) free(qspHostProfiles);
    qspInitHostFuncs();
    qspIsHostRegistryLocked = QSP_TRUE;
}

INLINE QSP_BOOL qspCheckHostName(QSPString name, QSP_BOOL isDotRequired)
{
    /* A valid identifier: no delimiters, no digit or type prefix at the start; the parts between dots aren't empty */
    QSP_BOOL hasDot = QSP_FALSE;
    QSP_CHAR *pos = name.Str, *partStart = name.Str;
    if (qspIsEmpty(name) || qspIsInClass(*pos, QSP_CHAR_DIGIT | QSP_CHAR_TYPEPREFIX)) return QSP_FALSE;
    for (; pos < name.End; ++pos)
    {
        if (qspIsInClass(*pos, QSP_CHAR_DELIM)) return QSP_FALSE;
        if (*pos == QSP_HOSTNAMESDELIM_CHAR)
        {
            if (pos == partStart) return QSP_FALSE;
            hasDot = QSP_TRUE;
            partStart = pos + 1;
        }
    }
    if (partStart == name.End) return QSP_FALSE;
    return (hasDot || !isDotRequired);
}

INLINE QSP_BOOL qspIsInStdNamespace(QSPString name)
{
    /* The name is in upper case */
    QSPString ns = QSP_STATIC_STR(QSP_HOSTSTDNAMESPACE);
    int nsLen = qspStrLen(ns);
    if (qspStrLen(name) < nsLen || qspStrsPartCompare(name, ns)) return QSP_FALSE;
    return (qspStrLen(name) == nsLen || name.Str[nsLen] == QSP_HOSTNAMESDELIM_CHAR);
}

INLINE QSPStdHostFunc *qspGetStdHostFunc(QSPString name)
{
    int i;
    for (i = 0; i < (int)(sizeof(qspStdHostFuncs) / sizeof(qspStdHostFuncs[0])); ++i)
    {
        if (qspStrsEqual(name, qspStringFromC(qspStdHostFuncs[i].Name)))
            return qspStdHostFuncs + i;
    }
    return 0;
}

INLINE QSPStdHostProfile *qspGetStdHostProfile(QSPString name)
{
    int i;
    for (i = 0; i < (int)(sizeof(qspStdHostProfiles) / sizeof(qspStdHostProfiles[0])); ++i)
    {
        if (qspStrsEqual(name, qspStringFromC(qspStdHostProfiles[i].Name)))
            return qspStdHostProfiles + i;
    }
    return 0;
}

INLINE int qspHostNameCompare(QSPString name, QSPString upperName)
{
    /* The registry keeps the names in upper case, the code can use any case */
    int delta;
    QSP_CHAR *pos1 = name.Str, *pos2 = upperName.Str;
    QSP_CHAR *end1 = name.End, *end2 = upperName.End;
    while (pos2 < end2 && pos1 < end1)
    {
        if ((delta = (int)(QSP_CHAR)QSP_CHRUPR(*pos1) - *pos2)) return delta;
        ++pos1, ++pos2;
    }
    return (pos1 == end1) ? ((pos2 == end2) ? 0 : -1) : 1;
}

INLINE QSPHostProfile *qspGetHostProfile(QSPString name)
{
    int i;
    for (i = 0; i < qspHostProfilesCount; ++i)
    {
        if (!qspHostNameCompare(name, qspHostProfiles[i].Name))
            return qspHostProfiles + i;
    }
    return 0;
}

INLINE QSP_BOOL qspParseHostVersion(QSPString version, int *parts)
{
    /* major.minor.patch: numbers without signs, spaces & leading zeros like in SemVer */
    int i, digit;
    QSP_CHAR *pos = version.Str, *end = version.End, *partStart;
    for (i = 0; i < QSP_HOSTVERSIONPARTS; ++i)
    {
        if (i)
        {
            if (pos >= end || *pos != QSP_HOSTNAMESDELIM_CHAR) return QSP_FALSE;
            ++pos;
        }
        partStart = pos;
        parts[i] = 0;
        while (pos < end && qspIsInClass(*pos, QSP_CHAR_DIGIT))
        {
            digit = *pos - QSP_FMT('0');
            if (parts[i] > (INT_MAX - digit) / 10) return QSP_FALSE;
            parts[i] = parts[i] * 10 + digit;
            ++pos;
        }
        if (pos == partStart) return QSP_FALSE;
        if (*partStart == QSP_FMT('0') && pos - partStart > 1) return QSP_FALSE;
    }
    return (pos == end);
}

INLINE int qspCompareHostVersions(int *first, int *second)
{
    int i;
    for (i = 0; i < QSP_HOSTVERSIONPARTS; ++i)
    {
        if (first[i] != second[i]) return (first[i] > second[i] ? 1 : -1);
    }
    return 0;
}

INLINE int qspHostFuncsOrderCompare(const void *index1, const void *index2)
{
    return qspStrsCompare(qspHostFuncs[*(int *)index1].Name, qspHostFuncs[*(int *)index2].Name);
}

INLINE int qspHostFuncNameCompare(const void *name, const void *index)
{
    return qspHostNameCompare(*(QSPString *)name, qspHostFuncs[*(int *)index].Name);
}

INLINE QSP_BOOL qspGetUpperName(QSPString name, QSPString *res)
{
    if (!qspCopyToNewText(name, res)) return QSP_FALSE;
    qspUpperStr(res);
    return QSP_TRUE;
}

int qspAddHostFunc(QSPString name, int minArgs, int maxArgs, int resType, QSP_BOOL isStatement)
{
    int index, *newOrder;
    QSPString upperName, origName;
    QSPStdHostFunc *stdFunc;
    QSPHostFunc *func, *newFuncs;
    if (qspIsHostRegistryLocked || qspIsInHostCall) return -1;
    if (minArgs < 0 || minArgs > maxArgs || maxArgs > QSP_HOSTMAXARGS) return -1;
    if (isStatement) resType = QSP_TYPE_UNDEF;
    switch (resType)
    {
    case QSP_TYPE_UNDEF:
    case QSP_TYPE_TUPLE:
    case QSP_TYPE_NUM:
    case QSP_TYPE_STR:
        break;
    default:
        return -1;
    }
    if (!qspCheckHostName(name, QSP_TRUE) || qspFindHostFunc(name) >= 0) return -1;
    if (!qspGetUpperName(name, &upperName)) return -1;
    if (qspIsInStdNamespace(upperName))
    {
        /* Only the standard functions with the standard signatures */
        stdFunc = qspGetStdHostFunc(upperName);
        if (!stdFunc || stdFunc->IsStatement != isStatement || stdFunc->MinArgsCount != minArgs ||
            stdFunc->MaxArgsCount != maxArgs || stdFunc->ResType != resType)
        {
            qspFreeString(&upperName);
            return -1;
        }
    }
    if (!qspCopyToNewText(name, &origName))
    {
        qspFreeString(&upperName);
        return -1;
    }
    /* The arrays can stay bigger than needed if the second allocation fails */
    index = qspHostFuncsCount;
    newFuncs = (QSPHostFunc *)realloc(qspHostFuncs, (index + 1) * sizeof(QSPHostFunc));
    if (newFuncs) qspHostFuncs = newFuncs;
    newOrder = (int *)realloc(qspHostFuncsOrder, (index + 1) * sizeof(int));
    if (newOrder) qspHostFuncsOrder = newOrder;
    if (!newFuncs || !newOrder)
    {
        qspFreeString(&upperName);
        qspFreeString(&origName);
        return -1;
    }
    func = qspHostFuncs + index;
    func->Name = upperName;
    func->OrigName = origName;
    func->MinArgsCount = (QSP_TINYINT)minArgs;
    func->MaxArgsCount = (QSP_TINYINT)maxArgs;
    func->ResType = (QSP_TINYINT)resType;
    func->IsStatement = isStatement;
    qspHostFuncsOrder[index] = index;
    qspHostFuncsCount = index + 1;
    qsort(qspHostFuncsOrder, qspHostFuncsCount, sizeof(int), qspHostFuncsOrderCompare);
    return index;
}

QSP_BOOL qspAddHostProfile(QSPString name, QSPString version)
{
    int i, parts[QSP_HOSTVERSIONPARTS];
    QSPString upperName, profileVersion;
    QSPHostProfile *profile, *newProfiles;
    if (qspIsHostRegistryLocked || qspIsInHostCall) return QSP_FALSE;
    if (!qspCheckHostName(name, QSP_FALSE) || !qspParseHostVersion(version, parts)) return QSP_FALSE;
    if (qspGetHostProfile(name)) return QSP_FALSE;
    if (!qspGetUpperName(name, &upperName)) return QSP_FALSE;
    if (qspIsInStdNamespace(upperName))
    {
        /* A known version of a standard profile, all its functions have to be registered */
        QSPStdHostProfile *stdProfile = qspGetStdHostProfile(upperName);
        if (!stdProfile || parts[0] != stdProfile->Version[0] || qspCompareHostVersions(parts, stdProfile->Version) > 0)
        {
            qspFreeString(&upperName);
            return QSP_FALSE;
        }
        for (i = 0; i < (int)(sizeof(qspStdHostFuncs) / sizeof(qspStdHostFuncs[0])); ++i)
        {
            if (!qspStrsEqual(upperName, qspStringFromC(qspStdHostFuncs[i].Profile))) continue;
            if (qspStdHostFuncs[i].Version[0] != parts[0] || qspCompareHostVersions(qspStdHostFuncs[i].Version, parts) > 0) continue;
            if (qspFindHostFunc(qspStringFromC(qspStdHostFuncs[i].Name)) < 0)
            {
                qspFreeString(&upperName);
                return QSP_FALSE;
            }
        }
    }
    if (!qspCopyToNewText(version, &profileVersion))
    {
        qspFreeString(&upperName);
        return QSP_FALSE;
    }
    newProfiles = (QSPHostProfile *)realloc(qspHostProfiles, (qspHostProfilesCount + 1) * sizeof(QSPHostProfile));
    if (!newProfiles)
    {
        qspFreeString(&upperName);
        qspFreeString(&profileVersion);
        return QSP_FALSE;
    }
    qspHostProfiles = newProfiles;
    profile = qspHostProfiles + qspHostProfilesCount;
    profile->Name = upperName;
    profile->Version = profileVersion;
    for (i = 0; i < QSP_HOSTVERSIONPARTS; ++i)
        profile->VersionParts[i] = parts[i];
    ++qspHostProfilesCount;
    return QSP_TRUE;
}

int qspFindHostFunc(QSPString name)
{
    int *index;
    if (!qspHostFuncsCount) return -1;
    index = (int *)bsearch(&name, qspHostFuncsOrder, qspHostFuncsCount, sizeof(int), qspHostFuncNameCompare);
    return (index ? *index : -1);
}

INLINE void qspNormalizeHostValues(QSPVariant *values, int count)
{
    /* The host gets the base types only: logical values are numbers, code is a string */
    while (--count >= 0)
    {
        values->Type = QSP_BASETYPE(values->Type);
        if (values->Type == QSP_TYPE_TUPLE)
        {
            int i;
            QSPField *field = QSP_PTUPLE(values).Fields;
            for (i = QSP_PTUPLE(values).FieldsCount; i > 0; --i, ++field)
                qspNormalizeHostValues(&field->Value, 1);
        }
        ++values;
    }
}

QSP_BOOL qspSetHostResult(QSPVariant *res, QSPVariant *value)
{
    QSPVariant result;
    if (!res) return QSP_FALSE;
    if (!qspCopyToNewVariant(value, &result)) return QSP_FALSE;
    qspNormalizeHostValues(&result, 1);
    qspFreeVariant(res);
    *res = result;
    return QSP_TRUE;
}

QSP_BOOL qspSetHostResultItems(QSPVariant *res, QSPVariant *items, int count)
{
    int i;
    QSPVariant result;
    if (!res) return QSP_FALSE;
    if (count < 0) count = 0;
    if (!qspNewTuple(count, &QSP_TUPLE(result))) return QSP_FALSE;
    for (i = 0; i < count; ++i)
    {
        QSP_TUPLE(result).Fields[i].NameIndex = 0;
        if (!qspCopyToNewVariant(items + i, &QSP_TUPLE(result).Fields[i].Value))
        {
            qspFreeTupleFields(QSP_TUPLE(result).Fields, i);
            free(QSP_TUPLE(result).Fields);
            return QSP_FALSE;
        }
    }
    result.Type = QSP_TYPE_TUPLE;
    qspNormalizeHostValues(&result, 1);
    qspFreeVariant(res);
    *res = result;
    return QSP_TRUE;
}

QSP_BOOL qspExecHostFunction(int index, QSPVariant *args, QSP_TINYINT count, QSPVariant *res)
{
    QSP_BOOL isOk;
    QSPCallState state;
    QSPVariant result;
    QSPHostFunc *func = qspHostFuncs + index;
    if (res && func->IsStatement)
    {
        /* A statement can't give a value, it gets called with @@ only */
        qspSetErrorWithDetails(QSP_ERR_HOSTFUNCNOTFOUND, func->Name);
        return QSP_FALSE;
    }
    qspNormalizeHostValues(args, count);
    qspInitVariant(&result, QSP_TYPE_UNDEF);
    qspPrepareCallback(&state, QSP_FALSE);
    qspIsInHostCall = QSP_TRUE;
    isOk = qspCallHostFunction(index, args, count, (func->IsStatement ? 0 : &result));
    qspIsInHostCall = QSP_FALSE;
    if (!qspFinalizeCallback(&state, QSP_FALSE))
    {
        qspFreeVariant(&result);
        return QSP_FALSE;
    }
    if (!isOk)
    {
        qspFreeVariant(&result);
        qspSetErrorWithDetails(QSP_ERR_HOSTFUNCFAILED, func->OrigName);
        return QSP_FALSE;
    }
    if (res)
    {
        /* The function guarantees the type of the result like the built-in functions do */
        if (QSP_ISDEF(func->ResType) && !qspConvertVariantTo(&result, func->ResType))
        {
            qspFreeVariant(&result);
            return QSP_FALSE;
        }
        *res = result;
    }
    else
        qspFreeVariant(&result);
    return QSP_TRUE;
}

void qspStatementHostCall(QSPVariant *args, QSP_TINYINT count, QSP_TINYINT QSP_UNUSED(extArg))
{
    /* The first argument is the index of the function, the call with @@ doesn't give a value */
    qspExecHostFunction((int)QSP_NUM(args[0]), args + 1, count - 1, 0);
}

void qspExecUserCall(QSPVariant *args, QSP_TINYINT count, QSPVariant *res)
{
    /* A call with @ or @@ of a name without a host function */
    int nameIndex;
    if (!qspGetLocNameIndexByArg(args, QSP_FALSE, &nameIndex)) return;
    if (!qspGetLoc(nameIndex))
    {
        QSPString name = qspGetNameText(nameIndex);
        int nsLen = qspStrLen(QSP_STATIC_STR(QSP_HOSTSTDNAMESPACE));
        /* A missing name of the namespace "qsp." is a missing host function */
        if (qspStrLen(name) > nsLen && qspIsInStdNamespace(name))
            qspSetErrorWithDetails(QSP_ERR_HOSTFUNCNOTFOUND, name);
        else
            qspSetError(QSP_ERR_LOCNOTFOUND);
        return;
    }
    qspExecLocWithArgs(nameIndex, args + 1, count - 1, QSP_TRUE, res);
}

void qspFunctionHostFunc(QSPVariant *args, QSP_TINYINT QSP_UNUSED(count), QSPVariant *res)
{
    QSP_PNUM(res) = QSP_TOBOOL(qspFindHostFunc(QSP_STR(args[0])) >= 0);
}

void qspFunctionHostProfile(QSPVariant *args, QSP_TINYINT QSP_UNUSED(count), QSPVariant *res)
{
    QSPHostProfile *profile = qspGetHostProfile(QSP_STR(args[0]));
    if (profile)
        qspCopyToNewText(profile->Version, &QSP_PSTR(res));
    else
        QSP_PSTR(res) = qspNullString;
}

void qspFunctionHostProfileMin(QSPVariant *args, QSP_TINYINT QSP_UNUSED(count), QSPVariant *res)
{
    int parts[QSP_HOSTVERSIONPARTS];
    QSPHostProfile *profile;
    if (!qspParseHostVersion(QSP_STR(args[1]), parts))
    {
        qspSetErrorWithDetails(QSP_ERR_INCORRECTVERSION, QSP_STR(args[1]));
        return;
    }
    profile = qspGetHostProfile(QSP_STR(args[0]));
    QSP_PNUM(res) = QSP_TOBOOL(profile && profile->VersionParts[0] == parts[0] &&
        qspCompareHostVersions(profile->VersionParts, parts) >= 0);
}

QSP_BOOL qspExecHostEvent(QSPString locName, QSPVariant *args, int count)
{
    int i;
    QSPVariant eventArgs[QSP_MAXSTATARGS];
    /* Refused without an error inside the callbacks, the host queues the events */
    if (qspIsInCallback || count < 0 || count > QSP_MAXSTATARGS || (count && !args)) return QSP_FALSE;
    qspPrepareExecution(QSP_FALSE);
    /* The values stay with the host */
    for (i = 0; i < count; ++i)
    {
        if (!qspCopyToNewVariant(args + i, eventArgs + i))
        {
            qspFreeVariants(eventArgs, i);
            return QSP_FALSE;
        }
    }
    qspNormalizeHostValues(eventArgs, count);
    qspExecLocByNameWithArgs(locName, eventArgs, (QSP_TINYINT)count, QSP_FALSE, 0);
    qspFreeVariants(eventArgs, count);
    return (QSP_BOOL)(qspErrorNum == 0);
}
