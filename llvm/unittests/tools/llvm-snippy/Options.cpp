//===-- Options.cpp ---------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "snippy/Support/Options.h"
#include "gtest/gtest.h"

using namespace llvm;
using namespace llvm::snippy;

TEST(SnippyOptions, ModelDependentAliasAndClone) {
  snippy::opt<bool> Opt("test-model-dependent", ModelDependent, cl::init(false));
  snippy::alias Alias("test-model-dependent-alias", snippy::aliasopt(Opt));
  auto &Storage = OptionsStorage::instance();
  auto &Stored = Storage.get("test-model-dependent");
  EXPECT_TRUE(Stored.isModelDependent());
  EXPECT_FALSE(Stored.isSpecified());
  EXPECT_EQ(&Stored, &Storage.get("test-model-dependent-alias"));

  EXPECT_FALSE(static_cast<cl::Option &>(Alias).addOccurrence(
      0, "test-model-dependent-alias", "false"));
  EXPECT_TRUE(Stored.isSpecified());
  EXPECT_FALSE(Opt.getValue());
  auto Copy = Stored.clone();
  EXPECT_TRUE(Copy->isModelDependent());
  EXPECT_TRUE(Copy->isSpecified());
}

TEST(SnippyOptions, ModelDependentListFromYamlAlias) {
  snippy::opt_list<std::string> Opt("test-model-list", ModelDependent);
  snippy::alias Alias("test-model-list-alias", snippy::aliasopt(Opt));
  OptionsMappingWrapper Wrapper;
  auto Err = loadYAMLFromBufferIgnoreUnknown(
      Wrapper, "options:\n  test-model-list-alias: [rw, rx]\n");
  ASSERT_FALSE(static_cast<bool>(Err)) << toString(std::move(Err));
  auto &Stored = OptionsStorage::instance().get("test-model-list");
  EXPECT_TRUE(Stored.isModelDependent());
  EXPECT_TRUE(Stored.isSpecified());
  ASSERT_EQ(Opt.size(), 2u);
  EXPECT_EQ(Opt[0], "rw");
  EXPECT_EQ(Opt[1], "rx");
}
