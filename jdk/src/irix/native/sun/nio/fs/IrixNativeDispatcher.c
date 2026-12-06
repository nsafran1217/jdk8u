/*
 * Copyright (c) 2026. IRIX port.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 * This code is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 only, as
 * published by the Free Software Foundation.  Oracle designates this
 * particular file as subject to the "Classpath" exception as provided
 * by Oracle in the LICENSE file that accompanied this code.
 *
 * This code is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * version 2 for more details (a copy is included in the LICENSE file that
 * accompanied this code).
 *
 * You should have received a copy of the GNU General Public License version
 * 2 along with this work; if not, write to the Free Software Foundation,
 * Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA.
 */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <mntent.h>

#include "jni.h"
#include "jni_util.h"

#include "sun_nio_fs_IrixNativeDispatcher.h"

static jfieldID entry_name;
static jfieldID entry_dir;
static jfieldID entry_fstype;
static jfieldID entry_options;

static jclass entry_cls;

static void throwUnixException(JNIEnv* env, int errnum) {
    jobject x = JNU_NewObjectByName(env, "sun/nio/fs/UnixException",
        "(I)V", errnum);
    if (x != NULL) {
        (*env)->Throw(env, x);
    }
}

JNIEXPORT void JNICALL
Java_sun_nio_fs_IrixNativeDispatcher_init(JNIEnv* env, jclass this)
{
    jclass clazz = (*env)->FindClass(env, "sun/nio/fs/UnixMountEntry");
    CHECK_NULL(clazz);
    entry_name = (*env)->GetFieldID(env, clazz, "name", "[B");
    CHECK_NULL(entry_name);
    entry_dir = (*env)->GetFieldID(env, clazz, "dir", "[B");
    CHECK_NULL(entry_dir);
    entry_fstype = (*env)->GetFieldID(env, clazz, "fstype", "[B");
    CHECK_NULL(entry_fstype);
    entry_options = (*env)->GetFieldID(env, clazz, "opts", "[B");
    CHECK_NULL(entry_options);
    entry_cls = (*env)->NewGlobalRef(env, clazz);
    if (entry_cls == NULL) {
        JNU_ThrowOutOfMemoryError(env, NULL);
        return;
    }
}

static jboolean setField(JNIEnv* env, jobject entry, jfieldID field, const char* s) {
    jsize len = (jsize)strlen(s);
    jbyteArray bytes = (*env)->NewByteArray(env, len);
    if (bytes == NULL) {
        return JNI_FALSE;
    }
    (*env)->SetByteArrayRegion(env, bytes, 0, len, (const jbyte*)s);
    (*env)->SetObjectField(env, entry, field, bytes);
    (*env)->DeleteLocalRef(env, bytes);
    return JNI_TRUE;
}

/*
 * All entries of /etc/mtab. The caller (IrixNativeDispatcher) is synchronized:
 * IRIX's getmntent(3) uses a static buffer.
 */
JNIEXPORT jobjectArray JNICALL
Java_sun_nio_fs_IrixNativeDispatcher_getmntentries(JNIEnv* env, jclass this)
{
    FILE* fp;
    struct mntent* m;
    int count = 0;
    int i;
    jobjectArray ret;

    fp = setmntent(MOUNTED, "r");
    if (fp == NULL) {
        throwUnixException(env, errno);
        return NULL;
    }
    while (getmntent(fp) != NULL) {
        count++;
    }
    rewind(fp);

    ret = (*env)->NewObjectArray(env, count, entry_cls, NULL);
    if (ret == NULL) {
        endmntent(fp);
        return NULL;
    }
    for (i = 0; i < count && (m = getmntent(fp)) != NULL; i++) {
        /* All the fields are set, so there is no need to call the constructor. */
        jobject entry = (*env)->AllocObject(env, entry_cls);
        if (entry == NULL ||
            !setField(env, entry, entry_name, m->mnt_fsname) ||
            !setField(env, entry, entry_dir, m->mnt_dir) ||
            !setField(env, entry, entry_fstype, m->mnt_type) ||
            !setField(env, entry, entry_options, m->mnt_opts)) {
            endmntent(fp);
            return NULL;
        }
        (*env)->SetObjectArrayElement(env, ret, i, entry);
        (*env)->DeleteLocalRef(env, entry);
    }
    endmntent(fp);
    return ret;
}
