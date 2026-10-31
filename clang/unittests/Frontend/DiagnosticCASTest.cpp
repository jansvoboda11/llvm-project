//===- unittests/Frontend/DiagnosticCASTest.cpp --------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Basic/DiagnosticCAS.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Frontend/TextDiagnosticBuffer.h"
#include "gtest/gtest.h"
#include <iterator>

using namespace clang;

namespace {

// Regression test for a diagnostic-registration gap: wiring up a new
// component's DIAG_START_CAS/DIAG_SIZE_CAS range in DiagnosticIDs.h is not
// enough by itself to make the component's diagnostics usable.
// DiagnosticIDs.cpp's StaticDiagInfo[] table also needs the matching
// #include of the generated *Kinds.inc file and a CATEGORY() entry in
// GetDiagInfo()'s offset-computation chain (AllDiagnostics.h separately
// needs the component's enum header, which is what makes `diagtool` build --
// not exercised by this unit test, verify that with a real `diagtool`
// build instead).
//
// Without the DiagnosticIDs.cpp half of the hookup, GetDiagInfo() can never
// find the CAS component's entries (they're not in the table at all), so it
// always returns nullptr for a CAS diagnostic ID.
// DiagnosticIDs::getDescription() then falls through to its custom-diagnostic
// path and hits `assert(CustomDiagInfo && "Invalid CustomDiagInfo")` --
// reproducibly aborting as soon as anything actually formats the diagnostic's
// message. `Diagnostic::FormatDiagnostic()` is exactly where that happens, and
// it's only invoked by consumers that care about the formatted text (e.g.
// TextDiagnosticBuffer, via the StoredDiagnostic it builds in
// HandleDiagnostic()) -- not by IgnoringDiagConsumer, which is why every
// pre-existing test using IgnoringDiagConsumer missed this.
TEST(DiagnosticCASTest, ErrCasCannotBeInitializedFormatsThroughRealConsumer) {
  DiagnosticOptions DiagOpts;
  TextDiagnosticBuffer *Buffer = new TextDiagnosticBuffer();
  DiagnosticsEngine Diags(DiagnosticIDs::create(), DiagOpts, Buffer);

  Diags.Report(diag::err_cas_cannot_be_initialized) << "reason";

  ASSERT_EQ(1, std::distance(Buffer->err_begin(), Buffer->err_end()));
  EXPECT_EQ("CAS cannot be initialized from the specified '-fcas-*' options: "
            "reason",
            Buffer->err_begin()->second);
}

} // namespace
