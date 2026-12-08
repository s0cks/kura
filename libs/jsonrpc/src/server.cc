#include <iostream>

#include "jsonrpc.h"

namespace jsonrpc {
struct WriteRequest {
  uv_write_t handle{};
  uv_buf_t buf{};
  std::string data{};

  explicit WriteRequest(json_t* doc) {
    data = json_dumps(doc, JSON_COMPACT);
    data.append("\n");
    buf = uv_buf_init(data.data(), static_cast<unsigned int>(data.size()));
  }
  ~WriteRequest() = default;
};

Server::Server() :
  loop_(LoopPtr(uv_loop_new())) {
#define INIT_PIPE(Name)                        \
  uv_pipe_init(loop_.get(), &Name##_pipe_, 0); \
  Name##_pipe_.data = this;

  INIT_PIPE(stdin);
  INIT_PIPE(stdout);
#undef INIT_PIPE
}

Server::~Server() = default;

void Server::Send(json_t* doc) {
  if (!doc)
    return;

  auto* wr = new WriteRequest(doc);
  int rc = uv_write(&wr->handle, reinterpret_cast<uv_stream_t*>(&stdout_pipe_), &wr->buf, 1,
                    [](uv_write_t* req, int status) {
                      if (status < 0)
                        std::cerr << "uv_write error: " << uv_strerror(status) << '\n';
                      delete reinterpret_cast<WriteRequest*>(req);
                    });
  if (rc < 0) {
    std::cerr << "uv_write failed: " << uv_strerror(rc) << '\n';
    delete wr;
  }
}

auto Server::Run() -> int {
#define OPEN_PIPE(Name, Index)                                               \
  if (int rc = uv_pipe_open(&Name##_pipe_, Index); rc < 0) {                 \
    std::cerr << "failed to open " << #Name << " pipe: " << uv_strerror(rc); \
    return EXIT_FAILURE;                                                     \
  }

  OPEN_PIPE(stdin, 0);
  OPEN_PIPE(stdout, 1);
#undef OPEN_PIPE

  ReadStart();
  const int code = uv_run(loop_.get(), UV_RUN_DEFAULT);
  uv_loop_close(loop_.get());
  return code;
}
}  // namespace jsonrpc
