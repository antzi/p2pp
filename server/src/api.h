#ifndef PEERIA_SERVER_API_H
#define PEERIA_SERVER_API_H

#include "config.h"
#include "http_server.h"
#include "node.h"

HttpResponse handleApiRequest(const HttpRequest &req, Node &node, const ServerConfig &cfg);

#endif
