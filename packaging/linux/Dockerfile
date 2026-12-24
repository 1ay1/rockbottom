# The toolchain the published Linux binary is built with: a current GCC, for
# C++26, against glibc 2.28, so that the window runs on anything from 2018 on.
# The compiler's own libraries are linked in; only glibc is the system's.
#
#   docker build -t rb-linux packaging/linux
#   docker run --rm -v "$PWD:/src" rb-linux [build directory]
FROM mambaorg/micromamba:2-debian12-slim
USER root
RUN case "$(uname -m)" in x86_64) sub=linux-64 ;; aarch64) sub=linux-aarch64 ;; esac \
 && micromamba create -y -q -p /opt/rb -c conda-forge \
      "gxx_$sub=16" "sysroot_$sub=2.28" cmake ninja git \
 && micromamba clean -a -y -q \
 && ln -s /opt/rb/bin/"$(uname -m)"-conda-linux-gnu-* /usr/local/bin/ \
 && git config --system --add safe.directory '*' || /opt/rb/bin/git config --system --add safe.directory '*'
ENV PATH=/opt/rb/bin:/usr/local/bin:/usr/bin:/bin
COPY build.sh /build.sh
ENTRYPOINT ["/bin/sh", "/build.sh"]
