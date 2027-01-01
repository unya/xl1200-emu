;;;; SPDX-License-Identifier: MIT
;;;; CLI entrypoint for GNS — Portable Common Lisp Genera Network Server.

(in-package #:gns)

(defun %print-usage (&optional (stream *standard-output*))
  (format stream "Usage: gns [OPTIONS]~%~
~%Portable Common Lisp Genera Network Server (Chaosnet CHUDP/TAP + TCP/UDP)~%~
~%Options:~%~
  --site <file.lisp>     Load declarative S-expression site config file~%~
  --chudp-port <port>    CHUDP UDP listen port (default: 42042)~%~
  --tcp-offset <n>       Add offset N to privileged TCP/UDP ports (e.g. 10000)~%~
  --tap <if>             Optional Linux L2 TAP interface (/dev/net/tun, 0x0804 + Chaos ARP)~%~
  --eth <if>             Optional Linux L2 AF_PACKET interface (veth/eth/bridge, 0x0804 + Chaos ARP)~%~
  --allow-eval           Enable opt-in Chaos EVAL server (disabled by default)~%~
  --verbose              Enable verbose protocol logging~%~
  --help, -h             Show this help message and exit~%"))

(defun %parse-cli-args (argv)
  "Parse CLI arguments into a plist of options."
  (let ((opts (list :site nil
                    :chudp-port nil
                    :tcp-offset nil
                    :tap nil
                    :eth nil
                    :allow-eval nil
                    :verbose nil
                    :help nil)))
    (loop while argv
          for arg = (pop argv)
          do (cond
               ((string= arg "--") nil)
               ((or (string= arg "--help") (string= arg "-h"))
                (setf (getf opts :help) t))
               ((string= arg "--verbose")
                (setf (getf opts :verbose) t))
               ((string= arg "--allow-eval")
                (setf (getf opts :allow-eval) t))
               ((string= arg "--site")
                (unless argv (error "--site requires a file path"))
                (setf (getf opts :site) (pop argv)))
               ((string= arg "--chudp-port")
                (unless argv (error "--chudp-port requires a port number"))
                (setf (getf opts :chudp-port) (parse-integer (pop argv))))
               ((string= arg "--tcp-offset")
                (unless argv (error "--tcp-offset requires an integer offset"))
                (setf (getf opts :tcp-offset) (parse-integer (pop argv))))
               ((string= arg "--tap")
                (unless argv (error "--tap requires an interface name"))
                (setf (getf opts :tap) (pop argv)))
               ((or (string= arg "--eth") (string= arg "--iface"))
                (unless argv (error "--eth requires an interface name"))
                (setf (getf opts :eth) (pop argv)))
               (t
                (error "Unknown option: ~A" arg))))
    opts))

(defun main (&optional (argv (command-line-arguments)))
  "CLI entrypoint for GNS."
  (handler-case
      (let ((opts (%parse-cli-args argv)))
        (when (getf opts :help)
          (%print-usage *standard-output*)
          (exit-process 0))
        (when (getf opts :verbose)
          (setf *verbose* t))
        (let ((site-path (getf opts :site)))
          (when site-path
            (gns-log "Loading site configuration: ~A" site-path)
            (load-site-file site-path :reset t)))
        (let* ((db *site-db*)
               (cfg (site-db-server-config db))
               (chudp-port (or (getf opts :chudp-port)
                               (server-config-chudp-port cfg)))
               (tcp-offset (or (getf opts :tcp-offset)
                               (server-config-tcp-offset cfg)))
               (tap-if (or (getf opts :tap)
                           (server-config-tap-interface cfg)))
               (eth-if (or (getf opts :eth)
                           (server-config-eth-interface cfg)))
               (local-addr (or (get-server-chaos-addr db) #o402)))
          (when (getf opts :allow-eval)
            (setf (server-config-allow-eval cfg) t))
          (reset-start-time)
          (let ((server (start-server :site-db db
                                      :config cfg
                                      :local-addr local-addr
                                      :chudp-port chudp-port
                                      :tcp-offset tcp-offset
                                      :udp-offset tcp-offset
                                      :tap-interface tap-if
                                      :eth-interface eth-if
                                      :enable-ip t
                                      :enable-chudp t)))
            (format t "~&GNS Genera Network Server started:~%~
  Host:       ~A (Chaos ~O)~%~
  Namespace:  ~A~%~
  CHUDP Hub:  UDP port ~D~%~
  L2 Chaos:   ~A~%~
  TCP/UDP:    offset ~D~%~
  NFILE root: ~A (auto SYS.TRANSLATIONS: ~A)~%~
  Spool dir:  ~A~%~
  Mail dir:   ~A~%~
  EVAL:       ~A~%"
                    (get-server-host-name db)
                    local-addr
                    (or (default-namespace-name db) "(none)")
                    (server-chudp-port server)
                    (if (server-tap server)
                        (format nil "~A (~A, MAC ~A)"
                                (tap-transport-interface (server-tap server))
                                (tap-transport-mode (server-tap server))
                                (format-mac-address (tap-transport-mac (server-tap server))))
                        "(disabled)")
                    tcp-offset
                    (server-config-nfile-root cfg)
                    (server-config-auto-sys-translations cfg)
                    (server-config-spool-dir cfg)
                    (server-config-mail-dir cfg)
                    (if (server-config-allow-eval cfg) "ENABLED" "disabled"))
            (force-output)
            (unwind-protect
                 (loop while (server-running-p server)
                       do (sleep 0.5))
              (stop-server server)))))
    #+sbcl
    (sb-sys:interactive-interrupt ()
      (format t "~&GNS shutting down.~%")
      (exit-process 0))
    (error (e)
      (format *error-output* "~&gns: error: ~A~%" e)
      (exit-process 1))))
