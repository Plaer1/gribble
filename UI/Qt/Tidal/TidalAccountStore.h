/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QByteArray>
#include <QObject>
#include <functional>
#include <memory>

namespace Ladybird {

class TidalAccountStore final : public QObject {
public:
    enum class Result {
        Success,
        Missing,
        Locked,
        Unavailable,
        Unsupported,
    };

    using Completion = std::function<void(Result, QByteArray)>;

    TidalAccountStore();
    ~TidalAccountStore() override;

    void lookup(QByteArray const& profile, QByteArray const& client, Completion);
    void save(QByteArray const& profile, QByteArray const& client, QByteArray payload, Completion);
    void remove(QByteArray const& profile, QByteArray const& client, Completion);

private:
    enum class Operation { Lookup,
        Save,
        Remove };
    struct Worker;
    void submit(Operation, QByteArray profile, QByteArray client, QByteArray payload, Completion);
    std::unique_ptr<Worker> m_worker;
};

}
