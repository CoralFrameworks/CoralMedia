/* Copyright (C) 2023 The Coral Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file except in
 * compliance with the License. You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software distributed under the License is
 * distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 */

// =============================================================
//  CoralMedia.cpp
//
//  The library has no translation unit of its own: every object in `coral-media` comes from the module
//  object libraries (src/media, src/codec, ...) merged into it, and a CMake target needs at least one
//  source. This file is that source, and the function below exists so the archive or shared object has
//  one definition of its own that says which framework it is.
// =============================================================

extern "C" {

/** Returns the CoralMedia ABI marker. */
int coralMediaLibraryAbi() {
  return 1;
}

} // extern "C"