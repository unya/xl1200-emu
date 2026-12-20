;;;; SPDX-License-Identifier: MIT
;;;; Ready-to-run S-expression Site Configuration for an Ivory XL1200 + GNS setup.
;;;;
;;;; Run with:
;;;;   tools/gns/bin/gns --site tools/gns/examples/local-site.lisp --tcp-offset 10000 --verbose
;;;;
;;;; Then boot ivory-xl1200 with:
;;;;   ./emu/build/ivory-xl1200 --eth-user --eth-chaos 127.0.0.1:42042

(define-namespace local-site
  :primary-name-server 'gns-srv
  :search-rules '(local-site)
  :descriptor-file "GNS-SRV:/sys/site/local-site-namespace.text")

(define-site local-site
  :pretty-name "Local Ivory XL1200 Site"
  :local-namespace 'local-site
  :site-directory "GNS-SRV:/sys/site/"
  :default-printer 'host-ps
  :host-for-bug-reports 'gns-srv
  :timezone :est)

(define-network chaos
  :site 'local-site
  :type :chaos)

(define-host gns-srv
  :site 'local-site
  :pretty-name "GNS Host Server"
  :system-type :unix42
  :machine-type :unix
  :addresses '((:chaos #o402)
               (:internet "10.0.2.2"))
  :services '((:file :chaos :nfile)
              (:file :tcp :nfile)
              (:namespace :chaos :namespace)
              (:namespace :tcp :namespace)
              (:namespace-timestamp :chaos-simple :namespace-timestamp)
              (:time :chaos-simple :time-simple)
              (:uptime :chaos-simple :uptime-simple)
              (:who-am-i :chaos-simple :who-am-i)
              (:chaos-status :chaos-simple :chaos-status)
              (:hardcopy :chaos :printer-queue)
              (:hardcopy :chaos :lgp)
              (:printer-queue-control :chaos :printer-queue)
              (:tape :chaos :rtape)
              (:mail :chaos :smtp)
              (:mail :tcp :smtp)
              (:notify :chaos-simple :notify)))

(define-host xl-a
  :site 'local-site
  :pretty-name "Ivory XL1200 Node A"
  :system-type :lispm
  :machine-type :xl1200
  :addresses '((:chaos #o401)
               (:internet "10.0.2.15"))
  :printer 'host-ps
  :services '((:chaos-status :chaos-simple :chaos-status)
              (:time :chaos-simple :time-simple)))

(define-user lisp-machine
  :login-name '("lispm" gns-srv)
  :lispm-name "Lisp Machine"
  :personal-name "Lisp Machine"
  :home-host 'gns-srv
  :mail-address '("lispm" gns-srv)
  :type :daemon)

(define-printer host-ps
  :site 'local-site
  :pretty-name "Host PostScript Spooler"
  :type :postscript
  :format '(:postscript :text)
  :host 'gns-srv
  :protocol '(:printer-queue :lgp))

(define-file-system local-root
  :host 'gns-srv
  :type :unix
  :root-directory "/"
  :pretty-name "GNS Local Root")

(define-server
  :host 'gns-srv
  :chudp-port 42042
  :tcp-offset 10000
  :nfile-root "./site-root"
  :auto-sys-translations t
  :spool-dir "./spool"
  :mail-dir "./mail"
  :tape-drives '(("0" . "./tapes/drive0.tap"))
  :allow-eval nil)
