/*
 * Copyright (C) 2026 The Coral Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef CORAL_EXECUTOR_MEDIA_EXECUTOR_H
#define CORAL_EXECUTOR_MEDIA_EXECUTOR_H

/**
 * @file MediaExecutor.h
 *
 * The umbrella include of the media executor module.
 *
 * A translation unit that drives the executor includes this file and gets the task model, the handle,
 * the configuration, the metrics, the resource pool, the child-process wrapper and the temporary
 * workspace. A translation unit that only implements a `MediaTask` can include `MediaTask.h` alone,
 * which is the smaller dependency.
 */

#include <coral/executor/MediaCancellation.h>
#include <coral/executor/MediaExecutorConfig.h>
#include <coral/executor/MediaExecutorMetrics.h>
#include <coral/executor/MediaResourcePool.h>
#include <coral/executor/MediaSubprocess.h>
#include <coral/executor/MediaTask.h>
#include <coral/executor/MediaTaskHandle.h>
#include <coral/executor/MediaTaskJournal.h>
#include <coral/executor/MediaTaskTypes.h>
#include <coral/executor/MediaTempWorkspace.h>
#include <coral/executor/MediaThreadPoolExecutor.h>

#endif // CORAL_EXECUTOR_MEDIA_EXECUTOR_H
